#pragma once
#include <events/events.hpp>
#include <functional>
#include <memory>
#include <moonlight/webrtc.hpp>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace streaming::webrtc {

using namespace wolf::core;

/**
 * @return true when Wolf was built with WebRTC support and the GStreamer `webrtcbin` element is installed
 */
bool is_available();

/**
 * Network settings applied to webrtcbin's ICE agent, the same ICE servers are returned to browsers by the
 * signaling `OPTIONS` request.
 */
using IceConfig = events::WebRTCIceConfig;

struct PeerParams {
  events::StreamSession session;
  moonlight::webrtc::OfferParams offer;
  moonlight::webrtc::MediaSelection media;
  std::string offer_sdp;
  std::string producer_id;
  bool hdr = false;
  moonlight::control::HdrMetadata hdr_metadata = moonlight::control::HDR10_METADATA;
  std::string app_name;
  std::string video_pipeline; ///< the app's WebRTC video pipeline for `media.video`, see events::App
  std::string audio_pipeline;
  IceConfig ice;
};

/**
 * Builds the gst-launch description of the combined consumer: video and audio branches (with the same
 * `interpipesrc_{session_id}_video|audio` names as the Moonlight pipelines) feeding one `webrtcbin name=wolf_webrtc`.
 *
 * @throws fmt::format_error when a configured pipeline uses an unknown placeholder
 */
std::string build_pipeline(const PeerParams &params);

/**
 * Turns the SDP produced by webrtcbin into the answer sent to the browser: Wolf's answer attributes are added at
 * the session level (before the first m-line) and, if `nat_ip` is set, every host candidate gets a copy with its
 * address replaced by `nat_ip`.
 */
std::string finalize_answer(std::string_view sdp, std::string_view app_name, const std::optional<std::string> &nat_ip);

/**
 * Handle to a running WebRTC session; created by the caller so that signaling can reach the pipeline before and
 * while `start_streaming_webrtc` runs. Thread safe.
 */
class Peer {
public:
  Peer();
  ~Peer();
  Peer(const Peer &) = delete;
  Peer &operator=(const Peer &) = delete;

  /**
   * Hand client candidates (from a trickle-ice-sdpfrag body) to the ICE agent
   * @return the number of candidates that were added; 0 when the stream is not running
   */
  std::size_t add_remote_candidates(std::string_view sdpfrag);

  struct Impl;
  std::shared_ptr<Impl> impl;
};

/**
 * Runs the WebRTC consumer pipeline for one session and blocks until it ends (EOS, error, stop or pause).
 *
 * `on_answer` is called exactly once, from a GStreamer thread: with the complete answer SDP (all local candidates
 * gathered, Wolf's answer attributes appended) or std::nullopt when negotiation failed.
 */
void start_streaming_webrtc(const std::shared_ptr<Peer> &peer,
                            const PeerParams &params,
                            const std::shared_ptr<events::EventBusType> &event_bus,
                            std::function<void(std::optional<std::string>)> on_answer);

} // namespace streaming::webrtc
