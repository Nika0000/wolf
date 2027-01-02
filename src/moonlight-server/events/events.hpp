#pragma once

#define BOOST_THREAD_PROVIDES_FUTURE_CONTINUATION
#define BOOST_THREAD_PROVIDES_FUTURE
#include <atomic>
#include <boost/thread.hpp>
#include <boost/thread/future.hpp>
#include <chrono>
#include <core/audio.hpp>
#include <core/input.hpp>
#include <core/virtual-display.hpp>
#include <cstddef>
#include <eventbus/event_bus.hpp>
#include <helpers/tsqueue.hpp>
#include <immer/array.hpp>
#include <immer/atom.hpp>
#include <immer/box.hpp>
#include <immer/map.hpp>
#include <immer/vector.hpp>
#include <moonlight/control.hpp>
#include <moonlight/data-structures.hpp>
#include <moonlight/webrtc.hpp>
#include <rfl.hpp>
#include <rfl/json.hpp>
#include <state/serialised_config.hpp>
#include <string_view>

namespace streaming::webrtc {
class Peer;
}

namespace wolf::core::events {

struct PairSignal {
  std::string client_ip;
  std::string host_ip;
  std::shared_ptr<boost::promise<std::string>> user_pin;
};

struct PlugDeviceEvent {
  std::string session_id;
  std::vector<std::map<std::string, std::string>> udev_events;
  std::vector<std::pair<std::string, std::vector<std::string>>> udev_hw_db_entries;
};

struct UnplugDeviceEvent {
  std::string session_id;
  std::vector<std::map<std::string, std::string>> udev_events;
  std::vector<std::pair<std::string, std::vector<std::string>>> udev_hw_db_entries;
};

using devices_atom_queue = TSQueue<immer::box<events::PlugDeviceEvent>>;
using RunnerTypes = rfl::TaggedUnion<"type", wolf::config::AppCMD, wolf::config::AppDocker>;

struct Runner {
  virtual ~Runner() = default;

  virtual void run(std::string_view session_id,
                   std::string_view app_state_folder,
                   std::string_view host_xdg_runtime_dir,
                   std::shared_ptr<events::devices_atom_queue> plugged_devices_queue,
                   const immer::array<std::string> &virtual_inputs,
                   const immer::array<std::pair<std::string, std::string>> &paths,
                   const immer::map<std::string, std::string> &env_variables,
                   std::string_view render_node) = 0;

  virtual RunnerTypes serialize() const = 0;
};

struct App {
  moonlight::App base;

  std::string video_producer_buffer_caps;

  std::string h264_gst_pipeline;
  std::string hevc_gst_pipeline;
  std::string av1_gst_pipeline;

  std::string render_node;

  std::string opus_gst_pipeline;
  bool start_virtual_compositor;
  bool start_audio_server;
  std::shared_ptr<Runner> runner;

  /**
   * Complete pipelines for browser (WebRTC) sessions, they end in `wolf_webrtc.` and are empty when the codec
   * is not available. The `webrtcbin name=wolf_webrtc` element is added by the WebRTC streaming code.
   */
  std::string h264_webrtc_gst_pipeline = "";
  std::string hevc_webrtc_gst_pipeline = "";
  std::string av1_webrtc_gst_pipeline = "";
  std::string opus_webrtc_gst_pipeline = "";

  /* The clip recorder, empty when clips are disabled */
  std::string h264_clip_gst_pipeline = "";
  std::string opus_clip_gst_pipeline = "";

  // Empty unless HDR is available. Every app gets the pipelines, Moonlight asks for 10-bit whatever the app
  std::string hdr_producer_buffer_caps = "";
  std::string hevc_hdr_gst_pipeline = "";
  std::string hevc_hdr_webrtc_gst_pipeline = "";
  std::string hevc_hdr_clip_gst_pipeline = "";
  // Also empty when the GPU or the encoder can't do AV1 in 10 bit
  std::string av1_hdr_gst_pipeline = "";
  std::string av1_hdr_webrtc_gst_pipeline = "";
};

struct Profile {
  const std::string id;
  const std::string name;
  const std::string icon_png_path;
  /**
   * The pin that is required to access the profile
   * If this is not set, then the profile is open to everyone
   */
  std::optional<std::vector<short>> pin;

  std::shared_ptr<immer::atom<immer::vector<immer::box<App>>>> apps;
};

/**
 * There's going to be one special profile
 * which is going to be the one that holds the apps that will be shown in the Moonlight UI
 */
constexpr std::string_view MOONLIGHT_PROFILE_ID = "moonlight-profile-id";

struct Lobby {
  const std::string id;
  const std::string name;
  const std::string started_by_profile_id;
  std::optional<std::string> icon_png_path;
  const bool multi_user;
  /**
   * The pin that is required to join and control the lobby
   * If this is not set, then the lobby is open to everyone
   */
  std::optional<std::vector<short>> pin;

  const bool stop_when_everyone_leaves;
  /**
   * The app that is currently running in the lobby
   */
  std::shared_ptr<Runner> runner;
  /**
   * The one of the CreateLobbyEvent, the clips of the lobby are filed after it
   */
  std::string runner_state_folder = "";
  /**
   * What the producer of the lobby outputs
   */
  virtual_display::DisplayMode display_mode = {};
  bool hdr = false;

  /**
   * A list of all currently connected sessions by their session_id
   */
  std::shared_ptr<immer::atom<immer::vector<immer::box<std::string /* session_id */>>>> connected_sessions =
      std::make_shared<immer::atom<immer::vector<immer::box<std::string>>>>();

  /**
   * The wayland display that is currently being used by the lobby
   */
  std::shared_ptr<immer::atom<virtual_display::wl_state_ptr>> wayland_display =
      std::make_shared<immer::atom<virtual_display::wl_state_ptr>>();

  /**
   * The audio sink that is currently being used by the lobby
   */
  std::shared_ptr<immer::atom<std::shared_ptr<audio::VSink>>> audio_sink =
      std::make_shared<immer::atom<std::shared_ptr<audio::VSink>>>();

  /**
   * A queue of devices that will be plugged into the runner when ready
   */
  std::shared_ptr<events::devices_atom_queue> plugged_devices_queue = std::make_shared<events::devices_atom_queue>();

  /**
   * Set by the first session to join, a lobby has a single clip recorder
   */
  std::shared_ptr<std::atomic<bool>> clip_recorder_started = std::make_shared<std::atomic<bool>>(false);
};

struct VideoSettings {
  int width;
  int height;
  int refresh_rate;
  std::string wayland_render_node;
  std::string runner_render_node;
  // A lobby create request without these gets the server's, one with hdr always does
  std::optional<std::string> video_producer_buffer_caps = std::nullopt;
  std::optional<bool> hdr = std::nullopt;
};

struct AudioSettings {
  int channel_count;
};

struct CreateLobbyEvent {
  const std::string id;
  std::string profile_id;
  const std::string name;
  const std::optional<std::string> icon_png_path;
  std::optional<std::vector<short>> pin = std::nullopt;
  const bool multi_user;
  const bool stop_when_everyone_leaves;

  const VideoSettings video_settings;

  const AudioSettings audio_settings;

  const config::ClientSettings client_settings = {};
  const std::string runner_state_folder;
  /**
   * The app that will be run in the lobby
   */
  std::shared_ptr<Runner> runner;

  /**
   * A promise to know when the lobby is up and running
   */
  rfl::Skip<std::shared_ptr<std::promise<bool>>> on_setup_over = std::make_shared<std::promise<bool>>();
};

struct JoinLobbyEvent {
  const std::string lobby_id;
  const std::string moonlight_session_id;
  std::optional<std::vector<short>> pin = std::nullopt;
  /**
   * A promise to know if there's been an error message
   */
  rfl::Skip<std::shared_ptr<std::promise<std::string>>> error_message = std::make_shared<std::promise<std::string>>();
};

struct LeaveLobbyEvent {
  const std::string lobby_id;
  const std::string moonlight_session_id;
};

struct StopLobbyEvent {
  const std::string lobby_id;
  std::optional<std::vector<short>> pin = std::nullopt;
};

struct DockerPullImageStartEvent {
  const std::string image_name;
};

struct DockerPullImageEndEvent {
  const std::string image_name;
  bool success;
};

struct DockerContainerCreated {
  std::string container_id;
  std::string hostname;
  std::string session_id;
};

struct DockerContainerStopped {
  std::string container_id;
  std::string hostname;
  std::string session_id;
};

using MouseTypes = std::variant<input::Mouse, virtual_display::WaylandMouse>;
using KeyboardTypes = std::variant<input::Keyboard, virtual_display::WaylandKeyboard>;
using TouchScreenTypes = std::variant<input::TouchScreen, virtual_display::WaylandTouchScreen>;
using JoypadTypes = std::variant<input::XboxOneJoypad, input::SwitchJoypad, input::PS5Joypad>;
using JoypadList = immer::map<int /* controller number */, std::shared_ptr<JoypadTypes>>;

enum class ColorRange {
  JPEG,
  MPEG
};

enum class ColorSpace : int {
  BT601,
  BT709,
  BT2020
};

/**
 * A VideoSession is created after the param exchange over RTSP
 */
struct VideoSession {
  wolf::core::virtual_display::DisplayMode display_mode;
  std::string gst_pipeline;
  std::string render_node;

  // A unique ID that identifies this session
  std::string session_id;
  /**
   * The interpipe source to listen to for this session.
   * Normally equal to session_id, but set to the lobby ID when joining a lobby
   * so that the encoder reads frames from the lobby's Wayland compositor.
   */
  std::string producer_id;

  std::uint16_t port;
  int timeout_ms;
  bool wait_for_ping = true;

  int packet_size;
  int frames_with_invalid_ref_threshold;
  int fec_percentage;
  int min_required_fec_packets;
  long bitrate_kbps;
  int slices_per_frame;

  ColorRange color_range;
  ColorSpace color_space;

  std::string client_ip;
  std::array<char, 16> rtp_secret_payload;
};

struct AudioSession {
  std::string gst_pipeline;

  // A unique ID that identifies this session
  std::string session_id;
  /**
   * The interpipe source to listen to for this session.
   * Normally equal to session_id, but set to the lobby ID when joining a lobby.
   */
  std::string producer_id;

  bool encrypt_audio;
  std::string aes_key;
  std::string aes_iv;

  std::uint16_t port;
  bool wait_for_ping = true;
  std::string client_ip;
  std::array<char, 16> rtp_secret_payload;

  int packet_duration;
  wolf::core::audio::AudioMode audio_mode;
};

/**
 * ICE settings for browser (WebRTC) sessions, applied to webrtcbin's ICE agent
 */
struct WebRTCIceConfig {
  std::string stun_server;              ///< "stun://host:port", empty for none
  std::string turn_server;              ///< "turn://user:pass@host:port", empty for none
  std::optional<unsigned> udp_port_min; ///< restrict the ICE UDP ports, needs both bounds
  std::optional<unsigned> udp_port_max;
  std::optional<std::string> nat_1to1_ip; ///< advertised in addition to the local host candidates
};

/**
 * Starts the WebRTC consumer of an existing StreamSession (see `transport`), there's no RTSP handshake nor RTP ping.
 * The offer has already been parsed (stream parameters and codec/payload types), `answer` is resolved with the
 * complete answer SDP or std::nullopt when the negotiation failed.
 */
struct WebRTCSession {
  std::string session_id;
  /**
   * The interpipe source to listen to for this session, see VideoSession::producer_id
   */
  std::string producer_id;

  std::string offer_sdp;
  moonlight::webrtc::OfferParams offer; ///< resolution, fps, bitrate, ...
  moonlight::webrtc::MediaSelection media;
  std::string app_name;
  WebRTCIceConfig ice;

  /** Created by the signaling endpoint so that it can add client ICE candidates while the pipeline runs */
  rfl::Skip<std::shared_ptr<streaming::webrtc::Peer>> peer;
  rfl::Skip<std::shared_ptr<boost::promise<std::optional<std::string>>>> answer;
};

struct IDRRequestEvent {
  // A unique ID that identifies this session
  std::string session_id;
};

struct PauseStreamEvent {
  std::string session_id;
};

struct ResumeStreamEvent {
  std::string session_id;
};

/**
 * Fired by the /api/v1/runners/pause and /resume endpoints; handled by the runner (e.g. runners/docker.cpp)
 * to actually freeze/unfreeze the underlying container via Docker's pause/unpause.
 *
 * Unlike PauseStreamEvent/ResumeStreamEvent, these are only fired for an explicit API pause/resume, never
 * on a plain client disconnect, so a freed container is always a deliberate pause.
 */
struct RunnerPauseEvent {
  std::string session_id;
};

struct RunnerResumeEvent {
  std::string session_id;
};

struct StopStreamEvent {
  std::string session_id;
  /**
   * When set, the runner should force-remove the container (and its volumes) once stopped,
   * instead of leaving it around / following WOLF_STOP_CONTAINER_ON_EXIT. Used by session deletion.
   */
  bool delete_container = false;
};

struct ClientWolfUIComboEvent {
  std::string session_id;
};

struct SwitchStreamProducerEvents {
  std::string session_id;
  /**
   * The source ID of the interpipe that will be used to produce the stream.
   */
  std::string interpipe_src_id;
  bool hdr = false;
};

struct SaveClipEvent {
  std::string session_id;
};

struct ClipSavedEvent {
  std::string session_id;
  std::optional<std::string> clip_id; // empty when the clip couldn't be saved
};

struct RTPVideoPingEvent {
  std::string client_ip;
  unsigned short client_port;
  rfl::Skip<std::shared_ptr<boost::asio::ip::udp::socket>> video_socket;
  std::optional<std::array<char, 16>> payload;
};

struct RTPAudioPingEvent {
  std::string client_ip;
  unsigned short client_port;
  rfl::Skip<std::shared_ptr<boost::asio::ip::udp::socket>> audio_socket;
  std::optional<std::array<char, 16>> payload;
};

struct StreamSession;

struct StartRunner {
  bool stop_stream_when_over = false;
  std::shared_ptr<Runner> runner;
  std::shared_ptr<StreamSession> stream_session;
};

using EventBusHandlers = dp::handler_registration<immer::box<PlugDeviceEvent>,
                                                  immer::box<PairSignal>,
                                                  immer::box<UnplugDeviceEvent>,
                                                  immer::box<StreamSession>,
                                                  immer::box<VideoSession>,
                                                  immer::box<AudioSession>,
                                                  immer::box<WebRTCSession>,
                                                  immer::box<IDRRequestEvent>,
                                                  immer::box<PauseStreamEvent>,
                                                  immer::box<ResumeStreamEvent>,
                                                  immer::box<RunnerPauseEvent>,
                                                  immer::box<RunnerResumeEvent>,
                                                  immer::box<StopStreamEvent>,
                                                  immer::box<ClientWolfUIComboEvent>,
                                                  immer::box<RTPVideoPingEvent>,
                                                  immer::box<RTPAudioPingEvent>,
                                                  immer::box<StartRunner>,
                                                  immer::box<JoinLobbyEvent>,
                                                  immer::box<LeaveLobbyEvent>,
                                                  immer::box<CreateLobbyEvent>,
                                                  immer::box<StopLobbyEvent>,
                                                  immer::box<SwitchStreamProducerEvents>,
                                                  immer::box<DockerContainerCreated>,
                                                  immer::box<DockerContainerStopped>,
                                                  immer::box<SaveClipEvent>,
                                                  immer::box<ClipSavedEvent>>;
using EventBusType = dp::event_bus<immer::box<PlugDeviceEvent>,
                                   immer::box<PairSignal>,
                                   immer::box<UnplugDeviceEvent>,
                                   immer::box<StreamSession>,
                                   immer::box<VideoSession>,
                                   immer::box<AudioSession>,
                                   immer::box<WebRTCSession>,
                                   immer::box<IDRRequestEvent>,
                                   immer::box<PauseStreamEvent>,
                                   immer::box<ResumeStreamEvent>,
                                   immer::box<RunnerPauseEvent>,
                                   immer::box<RunnerResumeEvent>,
                                   immer::box<StopStreamEvent>,
                                   immer::box<ClientWolfUIComboEvent>,
                                   immer::box<RTPVideoPingEvent>,
                                   immer::box<RTPAudioPingEvent>,
                                   immer::box<StartRunner>,
                                   immer::box<JoinLobbyEvent>,
                                   immer::box<LeaveLobbyEvent>,
                                   immer::box<CreateLobbyEvent>,
                                   immer::box<StopLobbyEvent>,
                                   immer::box<SwitchStreamProducerEvents>,
                                   immer::box<DockerContainerCreated>,
                                   immer::box<DockerContainerStopped>,
                                   immer::box<SaveClipEvent>,
                                   immer::box<ClipSavedEvent>>;
using EventsVariant = std::variant<immer::box<PlugDeviceEvent>,
                                   immer::box<PairSignal>,
                                   immer::box<UnplugDeviceEvent>,
                                   immer::box<StreamSession>,
                                   immer::box<VideoSession>,
                                   immer::box<AudioSession>,
                                   immer::box<WebRTCSession>,
                                   immer::box<IDRRequestEvent>,
                                   immer::box<PauseStreamEvent>,
                                   immer::box<ResumeStreamEvent>,
                                   immer::box<RunnerPauseEvent>,
                                   immer::box<RunnerResumeEvent>,
                                   immer::box<StopStreamEvent>,
                                   immer::box<ClientWolfUIComboEvent>,
                                   immer::box<RTPVideoPingEvent>,
                                   immer::box<RTPAudioPingEvent>,
                                   immer::box<StartRunner>,
                                   immer::box<JoinLobbyEvent>,
                                   immer::box<LeaveLobbyEvent>,
                                   immer::box<CreateLobbyEvent>,
                                   immer::box<StopLobbyEvent>,
                                   immer::box<SwitchStreamProducerEvents>,
                                   immer::box<DockerContainerCreated>,
                                   immer::box<DockerContainerStopped>,
                                   immer::box<SaveClipEvent>,
                                   immer::box<ClipSavedEvent>>;

/**
 * How a StreamSession reaches its client
 */
enum class SessionTransport {
  MOONLIGHT, ///< RTSP + ENet + RTP, started by the RTSP handshake
  WEBRTC     ///< Browser session, started by a WebRTCSession event
};

/**
 * A StreamSession is created when a Moonlight user call `launch`
 *
 * This will then be fired up in the event_bus so that the rtsp, command, audio and video threads
 * can start working their magic.
 */
struct StreamSession {
  moonlight::DisplayMode display_mode;
  int audio_channel_count;

  std::shared_ptr<EventBusType> event_bus;
  immer::box<wolf::config::ClientSettings> client_settings;
  std::shared_ptr<App> app;
  std::string app_local_state_folder;
  std::string app_host_state_folder;

  // gcm encryption keys
  std::string aes_key;
  std::string aes_iv;

  // Moonlight protocol extension to support IP-less connections
  std::array<char, 16> rtp_secret_payload;
  uint32_t enet_secret_payload;
  /**
   * A dirty hack in order to support RTSP without IP.
   *
   * Moonlight will parrot back the IP that we send out in the launch or resume HTTPs requests.
   * So we send out a fake unique IP for each session in order to identify the session back in the RTSP thread.
   */
  std::string rtsp_fake_ip;

  // client info
  std::string session_id;
  std::size_t client_id; // The client ID that owns this session
  std::string ip;

  unsigned short video_stream_port;
  unsigned short audio_stream_port;
  unsigned short control_stream_port;

  std::optional<int> idle_timeout_seconds;
  std::shared_ptr<std::atomic<std::int64_t>> last_input_at_ns = std::make_shared<std::atomic<std::int64_t>>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());

  /**
   * Set when the session has been explicitly paused via the API (/api/v1/runners/pause).
   *
   * Time spent in this state is not counted towards `idle_timeout_seconds`: the idle timeout
   * watchdog keeps shifting `last_input_at_ns` forward for as long as the session stays paused.
   * Note that this is *not* set by the PauseStreamEvent fired when a Moonlight client disconnects,
   * otherwise an abandoned session would never be reaped.
   */
  std::shared_ptr<std::atomic<bool>> paused = std::make_shared<std::atomic<bool>>(false);

  /**
   * Optional: the wayland display for the current session.
   * Will be only set during an active streaming and destroyed on stream end.
   */
  std::shared_ptr<immer::atom<virtual_display::wl_state_ptr>> wayland_display =
      std::make_shared<immer::atom<virtual_display::wl_state_ptr>>();

  std::shared_ptr<immer::atom<std::shared_ptr<audio::VSink>>> audio_sink =
      std::make_shared<immer::atom<std::shared_ptr<audio::VSink>>>();

  // virtual devices
  std::shared_ptr<std::optional<MouseTypes>> mouse = std::make_shared<std::optional<MouseTypes>>();
  std::shared_ptr<std::optional<KeyboardTypes>> keyboard = std::make_shared<std::optional<KeyboardTypes>>();
  std::shared_ptr<std::optional<TouchScreenTypes>> touch_screen =
      std::make_shared<std::optional<TouchScreenTypes>>(); /* Now added at the start */

  std::shared_ptr<immer::atom<JoypadList>> joypads = std::make_shared<immer::atom<JoypadList>>();

  /**
   * Bitmask (KEYBOARD_MODIFIERS) of the modifier keys the client is currently physically holding.
   * Used to avoid synthesizing a virtual press/release around keys the client already holds down.
   */
  std::shared_ptr<immer::atom<char>> held_modifiers = std::make_shared<immer::atom<char>>();

  std::shared_ptr<std::optional<input::PenTablet>> pen_tablet =
      std::make_shared<std::optional<input::PenTablet>>(); /* Optional, will be set on first use */

  /**
   * Tracks the current interpipe producer for this session.
   * Equals session_id by default; switched to a lobby ID on lobby join and restored on leave.
   * Shared so the lobby handler can update it after StreamSession is copied.
   */
  std::shared_ptr<immer::atom<std::string>> producer_id = std::make_shared<immer::atom<std::string>>("");

  SessionTransport transport = SessionTransport::MOONLIGHT;

  // Of the session's own video producer, fixed when it starts
  bool hdr = false;
};

} // namespace wolf::core::events
