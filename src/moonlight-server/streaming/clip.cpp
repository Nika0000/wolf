#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fmt/chrono.h>
#include <gstreamer-1.0/gst/app/gstappsink.h>
#include <gstreamer-1.0/gst/app/gstappsrc.h>
#include <gstreamer-1.0/gst/video/video-color.h>
#include <mutex>
#include <state/sessions.hpp>
#include <streaming/clip.hpp>
#include <thread>

namespace streaming::clip {

/* The stream encoders run with an infinite GOP, but a clip can only be cut on a keyframe */
constexpr auto KEYFRAME_INTERVAL_SEC = 2;
constexpr auto SAVE_TIMEOUT = 30 * GST_SECOND;
/* The decoder holds frames back, a thumbnail needs some after its keyframe */
constexpr std::size_t THUMBNAIL_DECODE_FRAMES = 10;

/** Records the producer of a session or of a lobby */
struct Recorder {
  /* The session or lobby id, interpipe names the producers after it */
  const std::string id;
  const GstClockTime duration;
  const bool hdr;
  /* The sessions that get this clip when they ask for one */
  const std::function<bool(const std::string &)> watched_by;
  /* NULL releases the encoder and forgets the clip, PAUSED keeps both */
  const std::function<GstState(const Recorder &)> wanted_state;
  gstreamer::gst_element_ptr pipeline{};
  immer::atom<Recording> recording{};
  std::atomic<bool> disconnected{false};
  std::atomic<bool> app_paused{false};
  std::atomic<bool> stopped{false};
  std::mutex context_mutex{};
  /* Set while the pipeline runs, the thread that runs it is the only one to change its state */
  gstreamer::gst_main_context_ptr context{};
};

static GstClockTime pts_of(const sample_ptr &sample) {
  return GST_BUFFER_PTS(gst_sample_get_buffer(sample.get()));
}

static bool is_keyframe(const sample_ptr &sample) {
  return !GST_BUFFER_FLAG_IS_SET(gst_sample_get_buffer(sample.get()), GST_BUFFER_FLAG_DELTA_UNIT);
}

static immer::flex_vector<sample_ptr> drop_older(immer::flex_vector<sample_ptr> samples, GstClockTime oldest) {
  std::size_t start = 0;
  while (start < samples.size() && pts_of(samples[start]) < oldest) {
    start++;
  }
  return std::move(samples).drop(start);
}

Recording add_video(Recording recording, sample_ptr sample, GstClockTime duration) {
  const auto newest = pts_of(sample);
  recording.video = std::move(recording.video).push_back(std::move(sample));

  std::size_t start = 0;
  for (std::size_t i = 1; i < recording.video.size() && pts_of(recording.video[i]) + duration <= newest; i++) {
    if (is_keyframe(recording.video[i])) {
      start = i;
    }
  }
  recording.video = std::move(recording.video).drop(start);
  recording.audio = drop_older(std::move(recording.audio), pts_of(recording.video.front()));
  return recording;
}

Recording add_audio(Recording recording, sample_ptr sample, GstClockTime duration) {
  const auto newest = pts_of(sample);
  recording.audio = std::move(recording.audio).push_back(std::move(sample));

  // Follows the start of the video, and stays bounded when there's no video to follow
  const auto limit = newest - std::min(newest, 2 * duration);
  const auto oldest = recording.video.empty() ? limit : std::max(limit, pts_of(recording.video.front()));
  recording.audio = drop_older(std::move(recording.audio), oldest);
  return recording;
}

std::filesystem::path clips_folder(const std::filesystem::path &wolf_state_folder,
                                   const std::filesystem::path &app_state_folder) {
  // A lobby gets its folder from the API, with a trailing slash the last part would be empty
  const auto folder = app_state_folder.has_filename() ? app_state_folder : app_state_folder.parent_path();
  // Outside of the app state folder: apps can write there and plant symlinks for Wolf to follow
  return wolf_state_folder / "clips" / folder.parent_path().filename() / folder.filename();
}

// <app_state_folder>/<app>/<time>, the layout of clips_folder
static std::string clip_id(const std::filesystem::path &video) {
  const auto app = video.parent_path();
  return (app.parent_path().filename() / app.filename() / video.stem()).generic_string();
}

/* The files with `extension` where clips_folder puts them */
static std::vector<std::filesystem::directory_entry> clip_files(const std::filesystem::path &wolf_state_folder,
                                                                std::string_view extension) {
  std::vector<std::filesystem::directory_entry> files;
  std::error_code ec; // there's no folder before the first clip
  for (auto entry = std::filesystem::recursive_directory_iterator(wolf_state_folder / "clips", ec);
       !ec && entry != std::filesystem::recursive_directory_iterator();
       entry.increment(ec)) {
    if (entry.depth() == 2 && entry->path().extension() == extension) {
      files.push_back(*entry);
    }
  }
  return files;
}

std::vector<SavedClip> list_clips(const std::filesystem::path &wolf_state_folder) {
  std::vector<SavedClip> clips;
  for (const auto &entry : clip_files(wolf_state_folder, ".mp4")) {
    std::error_code no_size, no_time; // deleted while we're looking at it
    const auto size = entry.file_size(no_size);
    const auto modified = entry.last_write_time(no_time);
    if (no_size || no_time) {
      continue;
    }
    const auto created = std::chrono::floor<std::chrono::seconds>(std::chrono::file_clock::to_sys(modified));
    const auto app = entry.path().parent_path();
    clips.push_back(SavedClip{.id = clip_id(entry.path()),
                              .app_state_folder = app.parent_path().filename().string(),
                              .app = app.filename().string(),
                              .created_at = created.time_since_epoch().count(),
                              .size = size});
  }
  std::sort(clips.begin(), clips.end(), [](const SavedClip &a, const SavedClip &b) {
    return a.created_at.value() > b.created_at.value();
  });
  return clips;
}

std::optional<std::filesystem::path> find_clip(const std::filesystem::path &wolf_state_folder, std::string_view id) {
  // Matched against the listing, so that an id can't point anywhere else
  const auto clips = list_clips(wolf_state_folder);
  if (std::none_of(clips.begin(), clips.end(), [&](const SavedClip &clip) { return clip.id.value() == id; })) {
    return std::nullopt;
  }
  return wolf_state_folder / "clips" / fmt::format("{}.mp4", id);
}

std::filesystem::path thumbnail_of(std::filesystem::path video) {
  return video.replace_extension(".jpg");
}

bool delete_clip(const std::filesystem::path &video) {
  std::error_code ec;
  std::filesystem::remove(thumbnail_of(video), ec);
  const bool removed = std::filesystem::remove(video, ec);
  if (ec) {
    logs::log(logs::warning, "[GSTREAMER] Failed to delete clip {}: {}", video.string(), ec.message());
  }
  return removed;
}

void remove_unfinished_clips(const std::filesystem::path &wolf_state_folder) {
  for (const auto &partial : clip_files(wolf_state_folder, ".part")) {
    auto video = partial.path();
    video.replace_extension();
    // The video gets its name last, its thumbnail can already be there
    std::error_code ec;
    std::filesystem::remove(thumbnail_of(video), ec);
    std::filesystem::remove(partial.path(), ec);
  }
}

// Copied because encoders may hand out pooled buffers, in running time because x264enc shifts its timestamps
static sample_ptr detach_sample(GstSample *sample) {
  auto buffer = gst_buffer_copy_deep(gst_sample_get_buffer(sample));
  auto segment = gst_sample_get_segment(sample);
  GST_BUFFER_PTS(buffer) = gst_segment_to_running_time(segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer));
  GST_BUFFER_DTS(buffer) = gst_segment_to_running_time(segment, GST_FORMAT_TIME, GST_BUFFER_DTS(buffer));
  sample_ptr detached(gst_sample_new(buffer, gst_sample_get_caps(sample), nullptr, nullptr), gst_sample_unref);
  gst_buffer_unref(buffer);
  return detached;
}

static GstFlowReturn
record(GstAppSink *appsink, Recorder *recorder, Recording (*add)(Recording, sample_ptr, GstClockTime)) {
  auto sample = gst_app_sink_pull_sample(appsink);
  if (!sample) {
    return GST_FLOW_ERROR;
  }
  auto detached = detach_sample(sample);
  gst_sample_unref(sample);
  // There's no running time for what falls outside of the segment
  if (GST_CLOCK_TIME_IS_VALID(pts_of(detached))) {
    recorder->recording.update(
        [&](const Recording &recording) { return add(recording, detached, recorder->duration); });
  }
  return GST_FLOW_OK;
}

static GstFlowReturn on_video_sample(GstAppSink *appsink, gpointer recorder) {
  return record(appsink, static_cast<Recorder *>(recorder), add_video);
}

static GstFlowReturn on_audio_sample(GstAppSink *appsink, gpointer recorder) {
  return record(appsink, static_cast<Recorder *>(recorder), add_audio);
}

// On the way to PLAYING the sources get the clock before their base time: what interpipe pushes in between is
// stamped far ahead, audiorate and videorate would fill up to it
static GstPadProbeReturn drop_ahead(GstPad *pad, GstPadProbeInfo *info, gpointer) {
  const auto pts = GST_BUFFER_PTS(GST_PAD_PROBE_INFO_BUFFER(info));
  const auto now = gst_element_get_current_running_time(GST_ELEMENT(GST_PAD_PARENT(pad)));
  return GST_CLOCK_TIME_IS_VALID(pts) && pts > now ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
}

static gboolean force_keyframe(gpointer video_sink) {
  force_idr(static_cast<GstElement *>(video_sink));
  return G_SOURCE_CONTINUE;
}

// Interpipe keys its listeners by element name, it must differ from the stream's and from a stopping recorder's
static std::string listener_id(const Recorder &recorder) {
  return fmt::format("{}_clip_{}", recorder.id, fmt::ptr(&recorder));
}

static void for_each_source(const Recorder &recorder, void (*fn)(GstElement *)) {
  for (const auto *kind : {"video", "audio"}) {
    const auto name = fmt::format("interpipesrc_{}_{}", listener_id(recorder), kind);
    if (auto src = gst_bin_get_by_name(GST_BIN(recorder.pipeline.get()), name.c_str())) {
      fn(src);
      gst_object_unref(src);
    }
  }
}

static gboolean apply_state(gpointer data) {
  auto &recorder = *static_cast<Recorder *>(data);
  const bool stopped = recorder.stopped;
  // In PAUSED the running time stands still, so the clip continues where it left off.
  // A pipeline in NULL drops what's posted on its bus, the EOS of end_pipeline included
  const auto state = stopped ? GST_STATE_READY : recorder.wanted_state(recorder);
  // A source that's started again asks its producer to renegotiate. If that's refused the start fails, yet the source
  // stays registered on the producer, which then pushes into freed memory
  for_each_source(recorder, [](GstElement *src) { g_object_set(src, "allow-renegotiation", FALSE, nullptr); });
  gst_element_set_state(recorder.pipeline.get(), state);
  for_each_source(recorder, [](GstElement *src) { g_object_set(src, "allow-renegotiation", TRUE, nullptr); });
  if (stopped) {
    end_pipeline(recorder.pipeline.get());
  } else if (state == GST_STATE_NULL) {
    recorder.recording.store(Recording{});
  }
  return G_SOURCE_REMOVE;
}

/* A state change can hang in GStreamer: it's left to the recorder thread, never done on the event bus */
static void request_state(Recorder &recorder) {
  std::lock_guard lock(recorder.context_mutex);
  if (recorder.context) {
    auto source = g_idle_source_new();
    g_source_set_callback(source, apply_state, &recorder, nullptr);
    g_source_attach(source, recorder.context.get());
    g_source_unref(source);
  }
}

static void stop(Recorder &recorder) {
  recorder.stopped = true;
  recorder.stopped.notify_all();
  request_state(recorder);
}

/** Sets `flag` on every `Event` of the session and pauses or resumes the recorder to match */
template <class Event>
static auto pause_on(const immer::box<events::StreamSession> &session,
                     const std::shared_ptr<Recorder> &recorder,
                     std::atomic<bool> Recorder::*flag,
                     bool value) {
  return session->event_bus->register_handler<immer::box<Event>>([=](const immer::box<Event> &ev) {
    if (ev->session_id == session->session_id) {
      (*recorder).*flag = value;
      request_state(*recorder);
    }
  });
}

static void feed(GstElement *pipeline, const char *appsrc_name, const immer::flex_vector<sample_ptr> &samples) {
  auto appsrc = gst_bin_get_by_name(GST_BIN(pipeline), appsrc_name);
  for (const auto &sample : samples) {
    gst_app_src_push_sample(GST_APP_SRC(appsrc), sample.get());
  }
  gst_app_src_end_of_stream(GST_APP_SRC(appsrc));
  gst_object_unref(appsrc);
}

void tone_map_pq(std::span<std::uint8_t> rgbx) {
  // SDR reference white of BT.2408, relative to the 10000 nits of PQ
  constexpr double WHITE = 203.0 / 10000.0;
  constexpr double KNEE = 0.8;
  std::array<double, 256> linear{};
  for (std::size_t code = 0; code < linear.size(); code++) {
    linear[code] = gst_video_transfer_function_decode(GST_VIDEO_TRANSFER_SMPTE2084, code / 255.0) / WHITE;
  }
  // Highlights roll off towards white instead of clipping
  const auto encode = [&](double value) {
    value = std::max(value, 0.0);
    if (value > KNEE) {
      value = 1 - (1 - KNEE) * std::exp((KNEE - value) / (1 - KNEE));
    }
    return static_cast<std::uint8_t>(
        std::lround(gst_video_transfer_function_encode(GST_VIDEO_TRANSFER_SRGB, value) * 255));
  };
  for (std::size_t i = 0; i + 4 <= rgbx.size(); i += 4) {
    const auto r = linear[rgbx[i]], g = linear[rgbx[i + 1]], b = linear[rgbx[i + 2]];
    // BT.2020 to BT.709
    rgbx[i] = encode(1.6605 * r - 0.5876 * g - 0.0728 * b);
    rgbx[i + 1] = encode(-0.1246 * r + 1.1329 * g - 0.0083 * b);
    rgbx[i + 2] = encode(-0.0182 * r - 0.1006 * g + 1.1187 * b);
  }
}

static GstPadProbeReturn tone_map_buffer(GstPad *, GstPadProbeInfo *info, gpointer) {
  auto buffer = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(info));
  GST_PAD_PROBE_INFO_DATA(info) = buffer;
  GstMapInfo map;
  if (gst_buffer_map(buffer, &map, GST_MAP_READWRITE)) {
    tone_map_pq({map.data, map.size});
    gst_buffer_unmap(buffer, &map);
  }
  return GST_PAD_PROBE_OK;
}

/**
 * Feeds the samples to the "video" and "audio" appsrc of `description` until its filesink "file" is done with them.
 * Nothing is left behind on failure.
 */
static bool write_file(const std::string &description,
                       const std::filesystem::path &path,
                       const immer::flex_vector<sample_ptr> &video,
                       const immer::flex_vector<sample_ptr> &audio) {
  GError *error = nullptr;
  auto pipeline = gst_parse_launch_full(description.c_str(), nullptr, GST_PARSE_FLAG_FATAL_ERRORS, &error);
  if (!pipeline) {
    logs::log(logs::error, "[GSTREAMER] Failed to write {}: {}", path.string(), error->message);
    g_error_free(error);
    return false;
  }

  auto file = gst_bin_get_by_name(GST_BIN(pipeline), "file");
  g_object_set(file, "location", path.c_str(), nullptr);
  gst_object_unref(file);

  if (auto tonemap = gst_bin_get_by_name(GST_BIN(pipeline), "tonemap")) {
    auto pad = gst_element_get_static_pad(tonemap, "src");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, tone_map_buffer, nullptr, nullptr);
    gst_object_unref(pad);
    gst_object_unref(tonemap);
  }

  gst_element_set_state(pipeline, GST_STATE_PLAYING);
  feed(pipeline, "video", video);
  if (!audio.empty()) {
    feed(pipeline, "audio", audio);
  }

  auto bus = gst_element_get_bus(pipeline);
  auto message =
      gst_bus_timed_pop_filtered(bus, SAVE_TIMEOUT, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
  const bool finished = message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
  std::error_code ec;
  // A decoder can reach the end without having produced anything
  const bool written = finished && !std::filesystem::is_empty(path, ec);
  if (!written) {
    if (message && !finished) {
      gst_message_parse_error(message, &error, nullptr);
    }
    logs::log(logs::error,
              "[GSTREAMER] Failed to write {}: {}",
              path.string(),
              error ? error->message : (finished ? "no data" : "timed out"));
    g_clear_error(&error);
    std::filesystem::remove(path, ec);
  }

  if (message) {
    gst_message_unref(message);
  }
  gst_object_unref(bus);
  gst_element_set_state(pipeline, GST_STATE_NULL);
  gst_object_unref(pipeline);
  return written;
}

static std::string_view parser_of(const sample_ptr &sample) {
  const auto caps = gst_caps_get_structure(gst_sample_get_caps(sample.get()), 0);
  return gst_structure_has_name(caps, "video/x-h265") ? "h265parse" : "h264parse";
}

static bool is_pq(const sample_ptr &sample) {
  const auto caps = gst_caps_get_structure(gst_sample_get_caps(sample.get()), 0);
  const auto name = gst_structure_get_string(caps, "colorimetry");
  GstVideoColorimetry colorimetry;
  return name && gst_video_colorimetry_from_string(&colorimetry, name) &&
         colorimetry.transfer == GST_VIDEO_TRANSFER_SMPTE2084;
}

static bool write_mp4(const Recording &recording, const std::filesystem::path &path) {
  if (recording.video.empty()) {
    logs::log(logs::warning, "[GSTREAMER] No clip to save yet");
    return false;
  }

  auto description = fmt::format("appsrc name=video format=time ! {} ! mp4mux name=mux faststart=true ! "
                                 "filesink name=file",
                                 parser_of(recording.video.front()));
  if (!recording.audio.empty()) {
    description += " appsrc name=audio format=time ! opusparse ! mux.";
  }
  std::error_code ec; // filesink reports a directory that couldn't be created
  std::filesystem::create_directories(path.parent_path(), ec);
  return write_file(description, path, recording.video, recording.audio);
}

/** A picture from close to the end of the clip */
static void write_thumbnail(const immer::flex_vector<sample_ptr> &video, const std::filesystem::path &path) {
  std::size_t keyframe = 0;
  for (std::size_t i = 1; i + THUMBNAIL_DECODE_FRAMES <= video.size(); i++) {
    if (is_keyframe(video[i])) {
      keyframe = i;
    }
  }
  const auto parser = parser_of(video.front());
  // openh264 only does H.264, HDR clips need whatever H.265 decoder the system has
  const auto decoder = parser == "h264parse" ? "openh264dec" : "decodebin";
  // videoconvert can't tone map: an HDR picture goes through it as PQ RGB, for the probe of "tonemap"
  const auto tone_mapping = is_pq(video.front()) ? "video/x-raw,format=RGBx,width=480,pixel-aspect-ratio=1/1 ! "
                                                   "identity name=tonemap ! videoconvert ! "
                                                 : "";
  // JPEG is full range BT.601, unlike what has been encoded
  write_file(fmt::format("appsrc name=video format=time ! {} ! {} ! videoconvert ! videoscale ! {}"
                         "video/x-raw,format=I420,width=480,pixel-aspect-ratio=1/1,colorimetry=1:4:0:0 ! "
                         "jpegenc snapshot=true ! filesink name=file",
                         parser,
                         decoder,
                         tone_mapping),
             path,
             video.drop(keyframe),
             {});
}

static void save_clip(const immer::box<Recording> &recording,
                      const std::filesystem::path &clips_dir,
                      const std::string &session_id,
                      const std::shared_ptr<events::EventBusType> &event_bus) {
  const auto now = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
  const auto path = clips_dir / fmt::format("{:%Y-%m-%d_%H-%M-%S}.mp4", now);
  // Only listed once it's whole and has its thumbnail
  const auto partial = std::filesystem::path(path) += ".part";

  bool saved = write_mp4(*recording, partial);
  if (saved) {
    write_thumbnail(recording->video, thumbnail_of(path));
    std::error_code ec;
    std::filesystem::rename(partial, path, ec);
    saved = !ec;
    if (saved) {
      logs::log(logs::info, "[GSTREAMER] Saved clip {}", path.string());
    } else {
      logs::log(logs::error, "[GSTREAMER] Failed to save clip {}: {}", path.string(), ec.message());
    }
  }
  event_bus->fire_event(immer::box<events::ClipSavedEvent>(
      events::ClipSavedEvent{.session_id = session_id,
                             .clip_id = saved ? std::optional(clip_id(path)) : std::nullopt}));
}

wolf::config::GstClipCfg fit_to_stream(wolf::config::GstClipCfg cfg, int width, int height) {
  const auto scale = std::min({1.0, static_cast<double>(cfg.width) / width, static_cast<double>(cfg.height) / height});
  cfg.width = static_cast<int>(std::lround(width * scale / 2)) * 2;
  cfg.height = static_cast<int>(std::lround(height * scale / 2)) * 2;
  return cfg;
}

const std::string &video_pipeline(const events::App &app, bool hdr) {
  return hdr ? app.hevc_hdr_clip_gst_pipeline : app.h264_clip_gst_pipeline;
}

static std::string
build_pipeline(const events::App &app, const Recorder &recorder, const wolf::config::GstClipCfg &cfg) {
  const auto name = listener_id(recorder);
  const auto video = fmt::format(fmt::runtime(video_pipeline(app, recorder.hdr)),
                                 fmt::arg("session_id", name),
                                 fmt::arg("producer_id", recorder.id),
                                 fmt::arg("width", cfg.width),
                                 fmt::arg("height", cfg.height),
                                 fmt::arg("fps", cfg.fps),
                                 fmt::arg("bitrate", cfg.bitrate),
                                 fmt::arg("vbv_buffer_size", cfg.bitrate / std::max(1, cfg.fps)),
                                 fmt::arg("slices_per_frame", 1),
                                 fmt::arg("color_range", "mpeg2"),
                                 fmt::arg("color_space", recorder.hdr ? "bt2020" : "bt709"));
  const auto audio = fmt::format(fmt::runtime(app.opus_clip_gst_pipeline),
                                 fmt::arg("session_id", name),
                                 fmt::arg("producer_id", recorder.id),
                                 fmt::arg("channels", 2),
                                 fmt::arg("bitrate", 96000),
                                 fmt::arg("packet_duration", 20));
  return fmt::format("{}\n{}", video, audio);
}

static void run_clip_pipeline(const std::shared_ptr<Recorder> &recorder,
                              const events::App &app,
                              const wolf::config::GstClipCfg &cfg,
                              const std::shared_ptr<immer::atom<gst_video_context::gst_context_ptr>> &video_context) {
  std::string pipeline;
  try {
    pipeline = build_pipeline(app, *recorder, cfg);
  } catch (const fmt::format_error &e) {
    logs::log(logs::error, "[GSTREAMER] Invalid clip pipeline template: {}", e.what());
    return;
  }
  logs::log(logs::debug, "Starting clip pipeline: \n{}", pipeline);

  NeedContextData context_data{.device_path = app.render_node, .gst_context = video_context};
  GSource *keyframe_timer = nullptr;

  run_pipeline(pipeline, [&](auto gst_pipeline) {
    recorder->pipeline = gst_pipeline;
    auto bus = gst_pipeline_get_bus(GST_PIPELINE(gst_pipeline.get()));
    gst_bus_set_sync_handler(bus, bus_sync_handler, &context_data, nullptr);
    gst_object_unref(bus);

    // The clip has a timeline of its own, without the pauses of the stream.
    // A paused or lagging recorder drops the oldest data, the default audio source would queue all of it
    for_each_source(*recorder, [](GstElement *src) {
      gst_util_set_object_arg(G_OBJECT(src), "stream-sync", "restart-ts");
      gst_util_set_object_arg(G_OBJECT(src), "leaky-type", "downstream");
      auto pad = gst_element_get_static_pad(src, "src");
      gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, drop_ahead, nullptr, nullptr);
      gst_object_unref(pad);
    });

    auto video_sink = gst_bin_get_by_name(GST_BIN(gst_pipeline.get()), "wolf_clip_video");
    GstAppSinkCallbacks video_callbacks = {nullptr};
    video_callbacks.new_sample = on_video_sample;
    gst_app_sink_set_callbacks(GST_APP_SINK(video_sink), &video_callbacks, recorder.get(), nullptr);

    auto audio_sink = gst_bin_get_by_name(GST_BIN(gst_pipeline.get()), "wolf_clip_audio");
    GstAppSinkCallbacks audio_callbacks = {nullptr};
    audio_callbacks.new_sample = on_audio_sample;
    gst_app_sink_set_callbacks(GST_APP_SINK(audio_sink), &audio_callbacks, recorder.get(), nullptr);
    gst_object_unref(audio_sink);

    keyframe_timer = g_timeout_source_new_seconds(KEYFRAME_INTERVAL_SEC);
    // The timer keeps the reference to the video sink
    g_source_set_callback(keyframe_timer, force_keyframe, video_sink, gst_object_unref);
    g_source_attach(keyframe_timer, g_main_context_get_thread_default());

    {
      std::lock_guard lock(recorder->context_mutex);
      recorder->context = {g_main_context_ref(g_main_context_get_thread_default()), ::g_main_context_unref};
    }
    // run_pipeline sets PLAYING once this returns, what changed before there was a context is applied after that
    request_state(*recorder);

    return immer::array<immer::box<events::EventBusHandlers>>{};
  });

  {
    std::lock_guard lock(recorder->context_mutex);
    recorder->context.reset();
  }
  recorder->pipeline.reset();
  if (keyframe_timer) {
    g_source_destroy(keyframe_timer);
    g_source_unref(keyframe_timer);
  }
}

/**
 * Records what `recorder` is about until one of the handlers of `follow` stops it,
 * those are the ones that know when that changes. A recorder that fails still answers, with no clip.
 */
static void run_recorder(const std::shared_ptr<Recorder> &recorder,
                         const events::App &app,
                         const wolf::config::GstClipCfg &cfg,
                         const std::filesystem::path &clips_dir,
                         const std::shared_ptr<events::EventBusType> &event_bus,
                         const std::shared_ptr<immer::atom<gst_video_context::gst_context_ptr>> &video_context,
                         const std::function<bool()> &gone,
                         const std::function<immer::array<immer::box<events::EventBusHandlers>>()> &follow) {
  // Not tied to the pipeline, they have to outlive one that fails
  const auto handlers = follow().push_back(event_bus->register_handler<immer::box<events::SaveClipEvent>>(
      [recorder, clips_dir, event_bus](const immer::box<events::SaveClipEvent> &ev) {
        if (!recorder->stopped && recorder->watched_by(ev->session_id)) {
          // Writing the file would block whoever fired the event
          std::thread(save_clip, recorder->recording.load(), clips_dir, ev->session_id, event_bus).detach();
        }
      }));
  // A stop fired before the handlers were there is only seen in what it has removed
  if (gone()) {
    stop(*recorder);
  }

  run_clip_pipeline(recorder, app, cfg, video_context);

  if (!recorder->stopped) {
    logs::log(logs::error, "[GSTREAMER] The clip recorder of {} failed, no clip can be saved", recorder->id);
    recorder->recording.store(Recording{});
    recorder->stopped.wait(false);
  }
}

void start_session_recorder(immer::box<events::StreamSession> session,
                            const wolf::config::GstClipCfg &cfg,
                            const std::filesystem::path &clips_dir,
                            std::shared_ptr<immer::atom<gst_video_context::gst_context_ptr>> video_context,
                            std::shared_ptr<immer::atom<immer::vector<events::StreamSession>>> running_sessions) {
  // The atom can't be moved, make_shared would have to
  std::shared_ptr<Recorder> recorder(
      new Recorder{.id = session->session_id,
                   .duration = static_cast<GstClockTime>(cfg.duration_sec) * GST_SECOND,
                   .hdr = session->hdr,
                   .watched_by =
                       [session](const std::string &session_id) {
                         return session_id == session->session_id && *session->producer_id->load() == session_id;
                       },
                   .wanted_state =
                       [session](const Recorder &recorder) {
                         // In a lobby what's on screen is recorded by the recorder of the lobby
                         if (*session->producer_id->load() != session->session_id) {
                           return GST_STATE_NULL;
                         }
                         return recorder.disconnected || recorder.app_paused ? GST_STATE_PAUSED : GST_STATE_PLAYING;
                       }});

  const auto clip_cfg = fit_to_stream(cfg, session->display_mode.width, session->display_mode.height);
  const auto gone = [&] { return !state::get_session_by_id(running_sessions->load().get(), session->session_id); };
  run_recorder(recorder, *session->app, clip_cfg, clips_dir, session->event_bus, video_context, gone, [&] {
    auto switch_producer_handler = session->event_bus->register_handler<immer::box<events::SwitchStreamProducerEvents>>(
        [session, recorder](const immer::box<events::SwitchStreamProducerEvents> &ev) {
          if (ev->session_id == session->session_id) {
            request_state(*recorder);
          }
        });

    auto stop_handler = session->event_bus->register_handler<immer::box<events::StopStreamEvent>>(
        [recorder](const immer::box<events::StopStreamEvent> &ev) {
          if (ev->session_id == recorder->id) {
            logs::log(logs::debug, "[GSTREAMER] Stopping clip pipeline: {}", recorder->id);
            stop(*recorder);
          }
        });

    return immer::array<immer::box<events::EventBusHandlers>>{
        std::move(switch_producer_handler),
        std::move(stop_handler),
        pause_on<events::PauseStreamEvent>(session, recorder, &Recorder::disconnected, true),
        pause_on<events::ResumeStreamEvent>(session, recorder, &Recorder::disconnected, false),
        // A WebRTC client is back once it sends a new offer, its control channel is optional
        pause_on<events::WebRTCSession>(session, recorder, &Recorder::disconnected, false),
        pause_on<events::RunnerPauseEvent>(session, recorder, &Recorder::app_paused, true),
        pause_on<events::RunnerResumeEvent>(session, recorder, &Recorder::app_paused, false)};
  });
}

void start_lobby_recorder(events::Lobby lobby,
                          std::shared_ptr<events::App> app,
                          const wolf::config::GstClipCfg &cfg,
                          const std::filesystem::path &clips_dir,
                          std::shared_ptr<events::EventBusType> event_bus,
                          std::shared_ptr<immer::atom<gst_video_context::gst_context_ptr>> video_context,
                          std::shared_ptr<immer::atom<immer::vector<events::Lobby>>> lobbies) {
  // A session leaves its lobby when its client disconnects, so these are all playing
  const auto players = lobby.connected_sessions;
  std::shared_ptr<Recorder> recorder(new Recorder{
      .id = lobby.id,
      .duration = static_cast<GstClockTime>(cfg.duration_sec) * GST_SECOND,
      .hdr = lobby.hdr,
      .watched_by =
          [players](const std::string &session_id) {
            const auto sessions = players->load();
            return std::any_of(sessions->begin(), sessions->end(), [&](const immer::box<std::string> &player) {
              return *player == session_id;
            });
          },
      .wanted_state =
          [players](const Recorder &) { return players->load()->empty() ? GST_STATE_PAUSED : GST_STATE_PLAYING; }});

  const auto clip_cfg = fit_to_stream(cfg, lobby.display_mode.width, lobby.display_mode.height);
  const auto gone = [&] { return !state::get_lobby_by_id(lobbies->load(), lobby.id); };
  run_recorder(recorder, *app, clip_cfg, clips_dir, event_bus, video_context, gone, [&] {
    // Players join and leave with one of these, after the lobby has been updated
    auto switch_producer_handler = event_bus->register_handler<immer::box<events::SwitchStreamProducerEvents>>(
        [recorder](const immer::box<events::SwitchStreamProducerEvents> &) { request_state(*recorder); });

    auto stop_handler = event_bus->register_handler<immer::box<events::StopLobbyEvent>>(
        [recorder](const immer::box<events::StopLobbyEvent> &ev) {
          if (ev->lobby_id == recorder->id) {
            logs::log(logs::debug, "[GSTREAMER] Stopping clip pipeline: {}", recorder->id);
            stop(*recorder);
          }
        });

    return immer::array<immer::box<events::EventBusHandlers>>{std::move(switch_producer_handler),
                                                              std::move(stop_handler)};
  });
}

} // namespace streaming::clip
