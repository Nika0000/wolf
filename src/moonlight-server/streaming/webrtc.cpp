#include <control/input_handler.hpp>
#include <core/gstreamer.hpp>
#include <gst/gst.h>
#include <helpers/logger.hpp>
#include <streaming/playout_delay.hpp>
#include <streaming/streaming.hpp>
#include <streaming/webrtc.hpp>

#ifdef WOLF_WEBRTC_ENABLED
#include <atomic>
#include <gst/sdp/sdp.h>
#include <gst/webrtc/webrtc.h>
#endif

namespace streaming::webrtc {

std::string build_pipeline(const PeerParams &params) {
  auto format = [&](const std::string &pipeline) {
    return fmt::format(fmt::runtime(pipeline),
                       fmt::arg("session_id", params.session.session_id),
                       fmt::arg("producer_id", params.producer_id),
                       fmt::arg("width", params.offer.width),
                       fmt::arg("height", params.offer.height),
                       fmt::arg("fps", params.offer.fps),
                       fmt::arg("bitrate", params.offer.bitrate_kbps),
                       fmt::arg("vbv_buffer_size", params.offer.bitrate_kbps / std::max(1u, params.offer.fps)),
                       fmt::arg("slices_per_frame", 1),
                       fmt::arg("channels", 2),
                       fmt::arg("color_range", "mpeg2"),
                       fmt::arg("color_space", params.offer.hdr ? "bt2020" : "bt709"),
                       fmt::arg("video_pt", static_cast<int>(params.media.video_pt)),
                       fmt::arg("audio_pt", static_cast<int>(params.media.audio_pt)));
  };
  return fmt::format("{}\n{}\nwebrtcbin name=wolf_webrtc bundle-policy=max-bundle latency=0",
                     format(params.video_pipeline),
                     format(params.audio_pipeline));
}

/**
 * Splits at '\n' keeping the terminators, so that joining the lines gives back the input
 */
static std::vector<std::string_view> split_lines(std::string_view text) {
  std::vector<std::string_view> lines;
  while (!text.empty()) {
    auto eol = text.find('\n');
    auto end = eol == std::string_view::npos ? text.size() : eol + 1;
    lines.push_back(text.substr(0, end));
    text.remove_prefix(end);
  }
  return lines;
}

/**
 * "a=candidate:<foundation> <component> <transport> <priority> <ip> <port> typ host ..." with the address replaced
 */
static std::optional<std::string> nat_copy_of_host_candidate(std::string_view line, std::string_view nat_ip) {
  if (!line.starts_with("a=candidate:") || line.find(" typ host") == std::string_view::npos) {
    return std::nullopt;
  }
  std::string copy(line);
  // the address is the 5th space separated field
  std::size_t start = 0;
  for (int field = 0; field < 4; field++) {
    start = copy.find(' ', start);
    if (start == std::string::npos) {
      return std::nullopt;
    }
    start++;
  }
  auto end = copy.find(' ', start);
  if (end == std::string::npos) {
    return std::nullopt;
  }
  copy.replace(start, end - start, nat_ip);
  return copy;
}

std::string finalize_answer(std::string_view sdp, std::string_view app_name, const std::optional<std::string> &nat_ip) {
  std::string out;
  bool attributes_added = false;
  for (auto line : split_lines(sdp)) {
    if (!attributes_added && line.starts_with("m=")) {
      out += moonlight::webrtc::serialize_answer_attributes(app_name);
      attributes_added = true;
    }
    out += line;
    if (nat_ip && !nat_ip->empty()) {
      if (auto copy = nat_copy_of_host_candidate(line, *nat_ip)) {
        // keep the terminator style of the original line
        if (!line.ends_with('\n')) {
          out += "\r\n";
        }
        out += *copy;
      }
    }
  }
  if (!attributes_added) {
    out += moonlight::webrtc::serialize_answer_attributes(app_name);
  }
  return out;
}

#ifdef WOLF_WEBRTC_ENABLED

constexpr guint ICE_GATHERING_TIMEOUT_MS = 4000;
constexpr std::string_view CONTROL_CHANNEL_PREFIX = "moonlight.control";

bool is_available() {
  static const bool available = []() {
    // The WebRTC pipeline needs all of these; a missing one means a GStreamer build without libnice/DTLS/SCTP
    for (const auto *element : {"webrtcbin", "nicesrc", "dtlssrtpenc", "sctpenc"}) {
      auto factory = gst_element_factory_find(element);
      if (!factory) {
        logs::log(logs::warning, "WebRTC streaming disabled: GStreamer element {} not found", element);
        return false;
      }
      gst_object_unref(factory);
    }
    register_playout_delay_extension();
    return true;
  }();
  return available;
}

struct Peer::Impl : std::enable_shared_from_this<Peer::Impl> {
  PeerParams params;
  std::function<void(std::optional<std::string>)> on_answer;
  std::atomic<bool> answered = false;
  std::atomic<bool> local_description_set = false;

  GstElement *pipeline = nullptr;  // not owned, valid while the pipeline runs
  GMainContext *context = nullptr; // not owned, the context of the pipeline's main loop
  std::vector<GSource *> sources;  // idle/timeout sources attached to `context`

  std::mutex mutex; // guards the GStreamer element handles below
  GstElement *webrtc = nullptr;
  GstWebRTCDataChannel *control = nullptr;

  std::mutex input_mutex; // handle_input mutates the session devices and the callbacks run on GStreamer threads
  std::optional<std::uint16_t> last_web_state_seq;
  moonlight::webrtc::KeyBitmap keys = {};

  void answer(std::optional<std::string> sdp) {
    if (!answered.exchange(true)) {
      on_answer(std::move(sdp));
    }
  }

  /** A failed negotiation: report it and wind the pipeline down */
  void fail(std::string_view reason) {
    logs::log(logs::warning, "[WEBRTC] Session {}: {}", params.session.session_id, reason);
    answer(std::nullopt);
    if (pipeline) {
      gst_element_send_event(pipeline, gst_event_new_eos());
    }
  }

  void send_control(std::string_view plaintext) {
    std::lock_guard lock(mutex);
    if (!control) {
      return;
    }
    GstWebRTCDataChannelState state;
    g_object_get(control, "ready-state", &state, nullptr);
    if (state != GST_WEBRTC_DATA_CHANNEL_STATE_OPEN) {
      return;
    }
    auto bytes = g_bytes_new(plaintext.data(), plaintext.size());
    g_signal_emit_by_name(control, "send-data", bytes);
    g_bytes_unref(bytes);
  }

  void on_message(std::span<const std::uint8_t> message) {
    using namespace moonlight::webrtc;
    auto decoded = decode_message(message);

    if (std::holds_alternative<IdrRequest>(decoded)) {
      params.session.event_bus->fire_event(
          immer::box<events::IDRRequestEvent>(events::IDRRequestEvent{.session_id = params.session.session_id}));
      return;
    }
    if (std::holds_alternative<DecodeError>(decoded)) {
      logs::log(logs::debug, "[WEBRTC] Dropping malformed control message ({} bytes)", message.size());
      return;
    }

    // Feedback might be requested long after the stream is gone (joypad callbacks outlive the pipeline)
    control::ControlFeedbackFn feedback = [weak = weak_from_this()](std::string_view plaintext) {
      if (auto impl = weak.lock()) {
        impl->send_control(plaintext);
      }
    };

    // Messages arrive on different channels/threads: keep decoding state and device mutation serialized
    std::lock_guard lock(input_mutex);
    std::vector<InputPacket> packets;
    if (auto *input = std::get_if<InputPacket>(&decoded)) {
      packets.push_back(std::move(*input));
    } else if (auto *state = std::get_if<WebState>(&decoded)) {
      if (!is_newer_sequence(last_web_state_seq, state->sequence_number)) {
        return;
      }
      last_web_state_seq = state->sequence_number;
      packets = diff(keys, state->keys);
      keys = state->keys;
    }
    for (auto &packet : packets) {
      control::handle_input(params.session,
                            feedback,
                            reinterpret_cast<moonlight::control::pkts::INPUT_PKT *>(packet.bytes.data()));
    }
  }

  /** The client opens `moonlight.control.*` channels, our own `moonlight.control` is also read from */
  void watch_channel(GstWebRTCDataChannel *channel);
  void handle_control_open();
  void create_control_channel();
  void finish_negotiation();
};

static void on_message_data(GstWebRTCDataChannel *, GBytes *data, gpointer user_data) {
  auto impl = static_cast<Peer::Impl *>(user_data);
  gsize size = 0;
  auto bytes = static_cast<const std::uint8_t *>(g_bytes_get_data(data, &size));
  if (bytes) {
    impl->on_message({bytes, size});
  }
}

static void on_data_channel(GstElement *, GstWebRTCDataChannel *channel, gpointer user_data) {
  auto impl = static_cast<Peer::Impl *>(user_data);
  gchar *label = nullptr;
  g_object_get(channel, "label", &label, nullptr);
  if (label && std::string_view(label).starts_with(CONTROL_CHANNEL_PREFIX)) {
    logs::log(logs::debug, "[WEBRTC] Session {}: data channel {}", impl->params.session.session_id, label);
    impl->watch_channel(channel);
  }
  g_free(label);
}

void Peer::Impl::watch_channel(GstWebRTCDataChannel *channel) {
  g_signal_connect(channel, "on-message-data", G_CALLBACK(on_message_data), this);
}

static void on_control_open(GstWebRTCDataChannel *, gpointer user_data) {
  static_cast<Peer::Impl *>(user_data)->handle_control_open();
}

void Peer::Impl::handle_control_open() {
  if (params.offer.hdr) {
    // HdrMode without metadata: 0x010e, length 1, enabled
    const char hdr_mode[] = {0x0e, 0x01, 0x01, 0x00, 0x01};
    send_control({hdr_mode, sizeof(hdr_mode)});
  }
}

void Peer::Impl::create_control_channel() {
  std::lock_guard lock(mutex);
  auto options = gst_structure_new("options", "ordered", G_TYPE_BOOLEAN, TRUE, nullptr);
  GstWebRTCDataChannel *channel = nullptr;
  g_signal_emit_by_name(webrtc, "create-data-channel", "moonlight.control", options, &channel);
  gst_structure_free(options);
  if (!channel) {
    logs::log(logs::warning, "[WEBRTC] Session {}: unable to create the control channel", params.session.session_id);
    return;
  }
  control = channel;
  watch_channel(channel);
  g_signal_connect(channel, "on-open", G_CALLBACK(on_control_open), this);
}

void Peer::Impl::finish_negotiation() {
  GstWebRTCSessionDescription *local = nullptr;
  g_object_get(webrtc, "local-description", &local, nullptr);
  if (!local) {
    fail("no local description");
    return;
  }
  gchar *text = gst_sdp_message_as_text(local->sdp);
  for (auto line : split_lines(text)) {
    if (line.starts_with("m=") || line.starts_with("a=rtpmap:") || line.starts_with("a=sendonly") ||
        line.starts_with("a=recvonly") || line.starts_with("a=sendrecv") || line.starts_with("a=inactive")) {
      logs::log(logs::debug, "[WEBRTC] Answer: {}", line.substr(0, line.find_last_not_of("\r\n") + 1));
    }
  }
  auto sdp = finalize_answer(text, params.app_name, params.ice.nat_1to1_ip);
  g_free(text);
  gst_webrtc_session_description_free(local);
  answer(std::move(sdp));
}

static void check_gathering_complete(Peer::Impl *impl) {
  GstWebRTCICEGatheringState state;
  g_object_get(impl->webrtc, "ice-gathering-state", &state, nullptr);
  if (state == GST_WEBRTC_ICE_GATHERING_STATE_COMPLETE && impl->local_description_set && !impl->answered) {
    impl->finish_negotiation();
  }
}

/**
 * webrtcbin is not a sink element, so an EOS event sent into the producers never makes the pipeline post EOS on its
 * bus. Post it ourselves: the bus watch installed by run_pipeline then quits the main loop.
 */
static void end_pipeline(GstElement *pipeline) {
  gst_element_post_message(pipeline, gst_message_new_eos(GST_OBJECT(pipeline)));
}

/** Debug aid: what the RTP payloaders are allowed to send to each webrtcbin sink pad */
static void log_sink_pad_caps(GstElement *webrtc, std::string_view when) {
  GValue item = G_VALUE_INIT;
  auto pads = gst_element_iterate_sink_pads(webrtc);
  while (gst_iterator_next(pads, &item) == GST_ITERATOR_OK) {
    auto pad = GST_PAD(g_value_get_object(&item));
    auto caps = gst_pad_query_caps(pad, nullptr);
    auto text = gst_caps_to_string(caps);
    logs::log(logs::debug, "[WEBRTC] {}: webrtcbin {} accepts {}", when, GST_PAD_NAME(pad), text);
    g_free(text);
    gst_caps_unref(caps);
    g_value_reset(&item);
  }
  g_value_unset(&item);
  gst_iterator_free(pads);
}

static void on_ice_gathering_state(GObject *, GParamSpec *, gpointer user_data) {
  check_gathering_complete(static_cast<Peer::Impl *>(user_data));
}

static std::string enum_nick(GType type, gint value) {
  auto klass = static_cast<GEnumClass *>(g_type_class_ref(type));
  auto entry = g_enum_get_value(klass, value);
  auto nick = entry ? std::string(entry->value_nick) : std::to_string(value);
  g_type_class_unref(klass);
  return nick;
}

static void on_connection_state(GObject *object, GParamSpec *, gpointer user_data) {
  auto impl = static_cast<Peer::Impl *>(user_data);
  GstWebRTCPeerConnectionState state;
  g_object_get(object, "connection-state", &state, nullptr);
  logs::log(logs::debug,
            "[WEBRTC] Session {}: connection state {}",
            impl->params.session.session_id,
            enum_nick(GST_TYPE_WEBRTC_PEER_CONNECTION_STATE, state));
}

/** Logs (once) when the first buffer crosses a pad, to see where the media stops */
static GstPadProbeReturn on_first_buffer(GstPad *pad, GstPadProbeInfo *, gpointer user_data) {
  auto caps = gst_pad_get_current_caps(pad);
  auto caps_text = caps ? gst_caps_to_string(caps) : nullptr;
  logs::log(logs::debug,
            "[WEBRTC] First buffer on {}, caps: {}",
            *static_cast<std::string *>(user_data),
            caps_text ? caps_text : "none");
  g_free(caps_text);
  if (caps) {
    gst_caps_unref(caps);
  }
  return GST_PAD_PROBE_REMOVE;
}

static void watch_first_buffer(GstPad *pad, std::string label) {
  gst_pad_add_probe(pad,
                    GST_PAD_PROBE_TYPE_BUFFER,
                    on_first_buffer,
                    new std::string(std::move(label)),
                    [](gpointer data) { delete static_cast<std::string *>(data); });
}

static void watch_media_flow(GstElement *pipeline, GstElement *webrtc) {
  // Every element of the producer chains (cudaupload, nvh265enc, rtph265pay, ...), webrtcbin internals excluded
  GValue item = G_VALUE_INIT;
  auto elements = gst_bin_iterate_elements(GST_BIN(pipeline));
  while (gst_iterator_next(elements, &item) == GST_ITERATOR_OK) {
    auto element = GST_ELEMENT(g_value_get_object(&item));
    if (auto pad = gst_element_get_static_pad(element, "src")) {
      watch_first_buffer(pad, fmt::format("{} src", GST_ELEMENT_NAME(element)));
      gst_object_unref(pad);
    }
    g_value_reset(&item);
  }
  g_value_unset(&item);
  gst_iterator_free(elements);

  item = G_VALUE_INIT;
  auto pads = gst_element_iterate_sink_pads(webrtc);
  while (gst_iterator_next(pads, &item) == GST_ITERATOR_OK) {
    auto pad = GST_PAD(g_value_get_object(&item));
    watch_first_buffer(pad, fmt::format("webrtcbin {}", GST_PAD_NAME(pad)));
    g_value_reset(&item);
  }
  g_value_unset(&item);
  gst_iterator_free(pads);
}

/**
 * A browser that went away (or never connected) ends up here: pause the session, as for a Moonlight disconnect.
 * The pipeline itself winds down in the PauseStreamEvent handler.
 */
static void on_ice_connection_state(GObject *object, GParamSpec *, gpointer user_data) {
  auto impl = static_cast<Peer::Impl *>(user_data);
  GstWebRTCICEConnectionState state;
  g_object_get(object, "ice-connection-state", &state, nullptr);
  logs::log(logs::debug,
            "[WEBRTC] Session {}: ICE connection state {}",
            impl->params.session.session_id,
            enum_nick(GST_TYPE_WEBRTC_ICE_CONNECTION_STATE, state));
  if (state == GST_WEBRTC_ICE_CONNECTION_STATE_DISCONNECTED || state == GST_WEBRTC_ICE_CONNECTION_STATE_FAILED) {
    logs::log(logs::debug, "[WEBRTC] Session {}: ICE connection lost, pausing", impl->params.session.session_id);
    impl->params.session.event_bus->fire_event(
        immer::box<events::PauseStreamEvent>(events::PauseStreamEvent{.session_id = impl->params.session.session_id}));
  }
}

/** Debug aid: one snapshot of the producer chains' last flow results and of the webrtcbin transceivers */
static gboolean on_media_snapshot(gpointer user_data) {
  auto impl = static_cast<Peer::Impl *>(user_data);
  auto session_id = impl->params.session.session_id;

  GValue item = G_VALUE_INIT;
  auto elements = gst_bin_iterate_elements(GST_BIN(impl->pipeline));
  while (gst_iterator_next(elements, &item) == GST_ITERATOR_OK) {
    auto element = GST_ELEMENT(g_value_get_object(&item));
    if (auto pad = gst_element_get_static_pad(element, "src")) {
      logs::log(logs::debug,
                "[WEBRTC] Snapshot {}: {} src last flow: {}",
                session_id,
                GST_ELEMENT_NAME(element),
                gst_flow_get_name(GST_PAD_LAST_FLOW_RETURN(pad)));
      gst_object_unref(pad);
    }
    g_value_reset(&item);
  }
  g_value_unset(&item);
  gst_iterator_free(elements);

  log_sink_pad_caps(impl->webrtc, "snapshot");

  GArray *transceivers = nullptr;
  g_signal_emit_by_name(impl->webrtc, "get-transceivers", &transceivers);
  if (transceivers) {
    for (guint i = 0; i < transceivers->len; i++) {
      auto transceiver = g_array_index(transceivers, GstWebRTCRTPTransceiver *, i);
      GstWebRTCKind kind;
      GstWebRTCRTPTransceiverDirection direction;
      guint mline;
      g_object_get(transceiver, "kind", &kind, "direction", &direction, "mlineindex", &mline, nullptr);
      logs::log(logs::debug,
                "[WEBRTC] Snapshot {}: transceiver {} kind={} direction={} mline={}",
                session_id,
                i,
                enum_nick(GST_TYPE_WEBRTC_KIND, kind),
                enum_nick(GST_TYPE_WEBRTC_RTP_TRANSCEIVER_DIRECTION, direction),
                mline);
    }
    g_array_unref(transceivers);
  }
  return G_SOURCE_REMOVE;
}

static gboolean on_gathering_timeout(gpointer user_data) {
  auto impl = static_cast<Peer::Impl *>(user_data);
  if (!impl->answered) {
    logs::log(logs::debug,
              "[WEBRTC] Session {}: ICE gathering timed out, answering with the candidates found so far",
              impl->params.session.session_id);
    impl->finish_negotiation();
  }
  return G_SOURCE_REMOVE;
}

static void on_answer_created(GstPromise *promise, gpointer user_data) {
  auto impl = static_cast<Peer::Impl *>(user_data);
  GstWebRTCSessionDescription *answer = nullptr;
  if (gst_promise_wait(promise) == GST_PROMISE_RESULT_REPLIED) {
    gst_structure_get(gst_promise_get_reply(promise), "answer", GST_TYPE_WEBRTC_SESSION_DESCRIPTION, &answer, nullptr);
  }
  if (!answer) {
    impl->fail("unable to create the answer");
    return;
  }

  g_signal_emit_by_name(impl->webrtc, "set-local-description", answer, nullptr);
  gst_webrtc_session_description_free(answer);
  impl->local_description_set = true;

  // All server candidates go in the answer (no server-side trickle): wait for gathering, but not forever
  auto timeout = g_timeout_source_new(ICE_GATHERING_TIMEOUT_MS);
  g_source_set_callback(timeout, on_gathering_timeout, impl, nullptr);
  g_source_attach(timeout, impl->context);
  impl->sources.push_back(timeout);
  check_gathering_complete(impl);
}

static void on_remote_description_set(GstPromise *promise, gpointer user_data) {
  auto impl = static_cast<Peer::Impl *>(user_data);
  if (gst_promise_wait(promise) != GST_PROMISE_RESULT_REPLIED) {
    impl->fail("the offer was rejected");
    return;
  }
  log_sink_pad_caps(impl->webrtc, "after the offer");
  impl->create_control_channel();

  auto answer_promise = gst_promise_new_with_change_func(on_answer_created, impl, nullptr);
  g_signal_emit_by_name(impl->webrtc, "create-answer", nullptr, answer_promise);
  gst_promise_unref(answer_promise);
}

static gboolean start_negotiation(gpointer user_data) {
  auto impl = static_cast<Peer::Impl *>(user_data);
  GstSDPMessage *sdp = nullptr;
  gst_sdp_message_new(&sdp);
  auto &offer = impl->params.offer_sdp;
  if (gst_sdp_message_parse_buffer(reinterpret_cast<const guint8 *>(offer.data()), offer.size(), sdp) != GST_SDP_OK) {
    gst_sdp_message_free(sdp);
    impl->fail("malformed SDP offer");
    return G_SOURCE_REMOVE;
  }

  auto description = gst_webrtc_session_description_new(GST_WEBRTC_SDP_TYPE_OFFER, sdp); // takes the sdp
  auto promise = gst_promise_new_with_change_func(on_remote_description_set, impl, nullptr);
  g_signal_emit_by_name(impl->webrtc, "set-remote-description", description, promise);
  gst_promise_unref(promise);
  gst_webrtc_session_description_free(description);
  return G_SOURCE_REMOVE;
}

static void configure_ice(GstElement *webrtc, const IceConfig &ice) {
  if (!ice.stun_server.empty()) {
    g_object_set(webrtc, "stun-server", ice.stun_server.c_str(), nullptr);
  }
  if (!ice.turn_server.empty()) {
    g_object_set(webrtc, "turn-server", ice.turn_server.c_str(), nullptr);
  }
  if (ice.udp_port_min && ice.udp_port_max) {
    GObject *agent = nullptr;
    g_object_get(webrtc, "ice-agent", &agent, nullptr);
    if (agent) {
      auto *klass = G_OBJECT_GET_CLASS(agent);
      if (g_object_class_find_property(klass, "min-rtp-port") && g_object_class_find_property(klass, "max-rtp-port")) {
        g_object_set(agent, "min-rtp-port", *ice.udp_port_min, "max-rtp-port", *ice.udp_port_max, nullptr);
      } else {
        logs::log(logs::warning, "[WEBRTC] This GStreamer version can't restrict the ICE UDP port range");
      }
      g_object_unref(agent);
    }
  }
}

/**
 * Transceivers created by linking a payloader have an unknown kind, so webrtcbin doesn't match them to the offer's
 * m-lines and answers video with an inactive VP8 line (the payloader then fails with "Can't use selected pt").
 * The kind is taken from the upstream payloader and the codec is pinned to what was selected from the offer. The video
 * payload type is left out: rtph265pay & co. only advertise 96-127, so pinning the browser's pt fails the negotiation.
 */
static void set_codec_preferences(GstElement *webrtc, const moonlight::webrtc::MediaSelection &media) {
  using moonlight::webrtc::VideoCodec;
  const char *video_name = media.video == VideoCodec::H265 ? "H265" : media.video == VideoCodec::AV1 ? "AV1" : "H264";

  GstIterator *it = gst_element_iterate_sink_pads(webrtc);
  GValue item = G_VALUE_INIT;
  while (gst_iterator_next(it, &item) == GST_ITERATOR_OK) {
    auto pad = GST_PAD(g_value_get_object(&item));
    GstPad *peer = gst_pad_get_peer(pad);
    GstCaps *peer_caps = peer ? gst_pad_query_caps(peer, nullptr) : nullptr;
    const char *peer_media = nullptr;
    if (peer_caps && !gst_caps_is_empty(peer_caps)) {
      peer_media = gst_structure_get_string(gst_caps_get_structure(peer_caps, 0), "media");
    }

    GstCaps *caps = nullptr;
    if (peer_media && g_str_equal(peer_media, "video")) {
      caps = gst_caps_new_simple("application/x-rtp",
                                 "media",
                                 G_TYPE_STRING,
                                 "video",
                                 "encoding-name",
                                 G_TYPE_STRING,
                                 video_name,
                                 "clock-rate",
                                 G_TYPE_INT,
                                 90000,
                                 nullptr);
    } else if (peer_media && g_str_equal(peer_media, "audio")) {
      caps = gst_caps_new_simple("application/x-rtp",
                                 "media",
                                 G_TYPE_STRING,
                                 "audio",
                                 "encoding-name",
                                 G_TYPE_STRING,
                                 "OPUS",
                                 "clock-rate",
                                 G_TYPE_INT,
                                 48000,
                                 "payload",
                                 G_TYPE_INT,
                                 media.audio_pt,
                                 nullptr);
    }
    if (caps) {
      GstWebRTCRTPTransceiver *transceiver = nullptr;
      g_object_get(pad, "transceiver", &transceiver, nullptr);
      if (transceiver) {
        g_object_set(transceiver, "codec-preferences", caps, nullptr);
        gst_object_unref(transceiver);
      }
      gst_caps_unref(caps);
    } else {
      logs::log(logs::warning, "[WEBRTC] Can't tell the media of {}", GST_PAD_NAME(pad));
    }
    if (peer_caps) {
      gst_caps_unref(peer_caps);
    }
    if (peer) {
      gst_object_unref(peer);
    }
    g_value_reset(&item);
  }
  g_value_unset(&item);
  gst_iterator_free(it);
}

Peer::Peer() : impl(std::make_shared<Impl>()) {}
Peer::~Peer() = default;

std::size_t Peer::add_remote_candidates(std::string_view sdpfrag) {
  std::lock_guard lock(impl->mutex);
  if (!impl->webrtc) {
    return 0;
  }
  auto candidates = moonlight::webrtc::parse_trickle_candidates(sdpfrag);
  for (const auto &candidate : candidates) {
    g_signal_emit_by_name(impl->webrtc, "add-ice-candidate", candidate.mline_index, candidate.candidate.c_str());
  }
  return candidates.size();
}

void start_streaming_webrtc(const std::shared_ptr<Peer> &peer,
                            const PeerParams &params,
                            const std::shared_ptr<events::EventBusType> &event_bus,
                            std::function<void(std::optional<std::string>)> on_answer) {
  auto &impl = *peer->impl;
  impl.params = params;
  impl.on_answer = std::move(on_answer);

  std::string pipeline;
  try {
    pipeline = build_pipeline(params);
  } catch (const fmt::format_error &e) {
    impl.fail(fmt::format("invalid WebRTC pipeline template: {}", e.what()));
    return;
  }
  logs::log(logs::debug, "Starting WebRTC pipeline: \n{}", pipeline);
  register_playout_delay_extension();

  auto started = run_pipeline(pipeline, [&](auto gst_pipeline) {
    impl.pipeline = gst_pipeline.get();
    impl.context = g_main_context_get_thread_default();
    auto webrtc = gst_bin_get_by_name(GST_BIN(gst_pipeline.get()), "wolf_webrtc");
    {
      std::lock_guard lock(impl.mutex);
      impl.webrtc = webrtc; // keeps the reference from gst_bin_get_by_name
    }
    configure_ice(webrtc, params.ice);
    set_codec_preferences(webrtc, params.media);
    log_sink_pad_caps(webrtc, "before the offer");
    auto snapshot = g_timeout_source_new(1500);
    g_source_set_callback(snapshot, on_media_snapshot, &impl, nullptr);
    g_source_attach(snapshot, impl.context);
    impl.sources.push_back(snapshot);
    for (auto line : split_lines(params.offer_sdp)) {
      if ((line.starts_with("a=rtpmap:") && line.find("H265") != std::string_view::npos) ||
          (line.starts_with("a=fmtp:") && line.find("tx-mode") != std::string_view::npos)) {
        logs::log(logs::debug, "[WEBRTC] Offer: {}", line.substr(0, line.find_last_not_of("\r\n") + 1));
      }
    }
    g_signal_connect(webrtc, "on-data-channel", G_CALLBACK(on_data_channel), &impl);
    g_signal_connect(webrtc, "notify::ice-gathering-state", G_CALLBACK(on_ice_gathering_state), &impl);
    g_signal_connect(webrtc, "notify::ice-connection-state", G_CALLBACK(on_ice_connection_state), &impl);
    g_signal_connect(webrtc, "notify::connection-state", G_CALLBACK(on_connection_state), &impl);
    watch_media_flow(gst_pipeline.get(), webrtc);

    // The negotiation runs inside the main loop, once the pipeline is playing
    auto idle = g_idle_source_new();
    g_source_set_callback(idle, start_negotiation, &impl, nullptr);
    g_source_attach(idle, impl.context);
    impl.sources.push_back(idle);

    /* Same behaviour as the Moonlight pipelines: the consumer is named after the session */
    auto idr_handler = event_bus->register_handler<immer::box<events::IDRRequestEvent>>(
        [sess_id = params.session.session_id, gst_pipeline](const immer::box<events::IDRRequestEvent> &ev) {
          if (ev->session_id == sess_id) {
            logs::log(logs::debug, "[GSTREAMER] Forcing IDR");
            wolf::core::gstreamer::send_message(
                gst_pipeline.get(),
                gst_structure_new("GstForceKeyUnit", "all-headers", G_TYPE_BOOLEAN, TRUE, NULL));
          }
        });

    auto pause_handler = event_bus->register_handler<immer::box<events::PauseStreamEvent>>(
        [sess_id = params.session.session_id, gst_pipeline](const immer::box<events::PauseStreamEvent> &ev) {
          if (ev->session_id == sess_id) {
            logs::log(logs::debug, "[GSTREAMER] Pausing WebRTC pipeline: {}", sess_id);
            // As with Moonlight, a resume re-negotiates everything, so the pipeline is torn down
            end_pipeline(gst_pipeline.get());
          }
        });

    auto switch_producer_handler = event_bus->register_handler<immer::box<events::SwitchStreamProducerEvents>>(
        [sess_id = params.session.session_id,
         gst_pipeline](const immer::box<events::SwitchStreamProducerEvents> &switch_ev) {
          if (switch_ev->session_id != sess_id) {
            return;
          }
          logs::log(logs::debug,
                    "[GSTREAMER] Switching WebRTC producer for {} to {}",
                    sess_id,
                    switch_ev->interpipe_src_id);
          for (const char *kind : {"video", "audio"}) {
            auto pipe_name = fmt::format("interpipesrc_{}_{}", sess_id, kind);
            if (auto src = gst_bin_get_by_name(GST_BIN(gst_pipeline.get()), pipe_name.c_str())) {
              auto interpipe = fmt::format("{}_{}", switch_ev->interpipe_src_id, kind);
              g_object_set(src, "listen-to", interpipe.c_str(), nullptr);
              gst_object_unref(src);
            } else {
              logs::log(logs::error, "[GSTREAMER] Failed to get {} interpipesrc for {}", kind, sess_id);
            }
          }
        });

    auto stop_handler = event_bus->register_handler<immer::box<events::StopStreamEvent>>(
        [sess_id = params.session.session_id, gst_pipeline](const immer::box<events::StopStreamEvent> &ev) {
          if (ev->session_id == sess_id) {
            logs::log(logs::debug, "[GSTREAMER] Stopping WebRTC pipeline: {}", sess_id);
            end_pipeline(gst_pipeline.get());
          }
        });

    return immer::array<immer::box<events::EventBusHandlers>>{std::move(idr_handler),
                                                              std::move(pause_handler),
                                                              std::move(switch_producer_handler),
                                                              std::move(stop_handler)};
  });

  // The pipeline is gone: nothing may touch its elements anymore, and a pending offer will never be answered
  for (auto source : impl.sources) {
    g_source_destroy(source);
    g_source_unref(source);
  }
  impl.sources.clear();
  {
    std::lock_guard lock(impl.mutex);
    if (impl.control) {
      gst_object_unref(impl.control);
      impl.control = nullptr;
    }
    if (impl.webrtc) {
      gst_object_unref(impl.webrtc);
      impl.webrtc = nullptr;
    }
  }
  impl.pipeline = nullptr;
  impl.context = nullptr;
  if (!started) {
    logs::log(logs::warning, "[WEBRTC] Session {}: the pipeline failed to start", params.session.session_id);
  }
  impl.answer(std::nullopt);
}

#else

struct Peer::Impl {};

Peer::Peer() : impl(std::make_shared<Impl>()) {}
Peer::~Peer() = default;

std::size_t Peer::add_remote_candidates(std::string_view) {
  return 0;
}

bool is_available() {
  return false;
}

void start_streaming_webrtc(const std::shared_ptr<Peer> &,
                            const PeerParams &,
                            const std::shared_ptr<events::EventBusType> &,
                            std::function<void(std::optional<std::string>)> on_answer) {
  on_answer(std::nullopt);
}

#endif

} // namespace streaming::webrtc
