#pragma once

#include <rfl.hpp>

namespace wolf::config {

enum class ControllerType {
  XBOX,
  PS,
  NINTENDO,
  AUTO
};

struct ClientSettings {
  uint run_uid = 1000;
  uint run_gid = 1000;
  /* A list of forced controller overrides, the position in the array denotes the controller number */
  std::vector<ControllerType> controllers_override = {};
  /* Values above 1.0 will make it faster, between 0.0 and 1.0 will make it slower */
  float mouse_acceleration = 1.0;
  /* (vertical scroll) Values above 1.0 will make it faster, between 0.0 and 1.0 will make it slower */
  float v_scroll_acceleration = 1.0;
  /* (horizontal scroll) Values above 1.0 will make it faster, between 0.0 and 1.0 will make it slower */
  float h_scroll_acceleration = 1.0;
  /* Motion-capable virtual pad override. When `controllers_override[slot]`
   * is unset, the client advertises GYRO/ACCELEROMETER, AND this is
   * anything other than `AUTO`, Wolf creates this controller type
   * instead of the auto-detected one. `AUTO` (default) defers to the
   * auto-detection logic (which promotes UNKNOWN-with-motion clients
   * to PS so motion routes — see `create_new_joypad` in
   * control/input_handler.cpp). Sibling to `controllers_override`:
   * same shape of "operator wants type X" but gated on the client
   * actually having motion to forward. */
  ControllerType motion_controller_override = ControllerType::AUTO;
};

struct PairedClient {
  std::string client_cert;
  std::string app_state_folder;
  ClientSettings settings = {};
  /* Browser (WebRTC) clients: hex SHA-256 of their bearer token, `client_cert` is empty for them */
  std::optional<std::string> web_token_hash = std::nullopt;
};

struct GstEncoderDefault {
  std::string video_params;
  std::string video_params_zero_copy;
  /* Zero copy only, outputs the 10-bit frames an HDR stream needs */
  std::optional<std::string> video_params_hdr;
};

struct GstEncoder {
  std::string plugin_name;
  std::vector<std::string> check_elements;
  std::optional<std::string> video_params;
  std::optional<std::string> video_params_zero_copy;
  std::string encoder_pipeline;
  std::optional<std::string> encoder_pipeline_hdr;
};

struct GstVideoCfg {
  std::string default_source;
  std::string default_sink;
  std::map<std::string, GstEncoderDefault> defaults;
  std::optional<bool> hdr;
  std::optional<int> hdr_max_luminance;

  std::vector<GstEncoder> av1_encoders;
  std::vector<GstEncoder> hevc_encoders;
  std::vector<GstEncoder> h264_encoders;
};

struct GstAudioCfg {
  std::string default_source;
  std::string default_audio_params;
  std::string default_opus_encoder;
  std::string default_sink;
};

/**
 * Optional overrides for the browser (WebRTC) pipelines, each falls back to a built-in default.
 * Placeholders: {video_pt}, {audio_pt} in addition to the usual session ones.
 */
struct GstWebRTCCfg {
  std::optional<std::string> h264_video_sink;
  std::optional<std::string> hevc_video_sink;
  std::optional<std::string> av1_video_sink;
  std::optional<std::string> audio_pipeline;
};

/**
 * Keeps the last `duration_sec` of every session and lobby in memory, encoded apart from the stream, ready to be saved
 * as MP4
 */
struct GstClipCfg {
  bool enabled = false;
  /* The largest size of a clip, which keeps the aspect ratio of the stream */
  int width = 1920;
  int height = 1080;
  int fps = 30;
  int bitrate = 8000; /* kbps */
  int duration_sec = 30;
  /* Replaces the H.264 encoder of the stream, the default VA-API ones run at a constant QP and ignore `bitrate` */
  std::optional<std::string> h264_encoder;
};

struct GstreamerSettings {
  GstVideoCfg video;
  GstAudioCfg audio;
  std::optional<GstWebRTCCfg> webrtc;
  std::optional<GstClipCfg> clip;
};

struct AppCMD {
  using Tag = rfl::Literal<"process", "Process">;
  std::string run_cmd;
};

struct AppDocker {
  using Tag = rfl::Literal<"docker", "Docker">;
  std::string name;
  std::string image;
  std::vector<std::string> mounts;
  std::vector<std::string> env;
  std::vector<std::string> devices;
  std::vector<std::string> ports;
  std::optional<std::string> base_create_json;
};

struct BaseAppVideoOverride {
  std::optional<std::string> source;
  std::optional<std::string> sink;
  std::optional<std::string> producer_buffer_caps;
  std::optional<std::string> video_params;
  std::optional<std::string> video_params_zero_copy;
  std::optional<std::string> h264_encoder;
  std::optional<std::string> hevc_encoder;
  std::optional<std::string> av1_encoder;
};

struct BaseAppAudioOverride {
  std::optional<std::string> source;
  std::optional<std::string> audio_params;
  std::optional<std::string> opus_encoder;
  std::optional<std::string> sink;
};

struct BaseApp {
  std::string title;
  std::optional<std::string> icon_png_path;
  std::optional<std::string> render_node;
  std::optional<BaseAppVideoOverride> video;
  std::optional<BaseAppAudioOverride> audio;
  std::optional<bool> start_virtual_compositor;
  std::optional<bool> start_audio_server;
  rfl::TaggedUnion<"type", AppCMD, AppDocker> runner =
      AppCMD{}; // We have to provide a default or rfl::DefaultIfMissing will fail
};

struct Profile {
  std::string id;
  std::optional<std::string> name;
  std::optional<std::string> icon_png_path;
  std::optional<std::vector<short>> pin;

  std::vector<BaseApp> apps;
};

struct WolfConfig {
  std::string hostname;
  std::string uuid;
  int config_version = 5;
  std::vector<PairedClient> paired_clients;
  std::vector<Profile> profiles;
  GstreamerSettings gstreamer;
};

struct BaseConfig {
  std::optional<int> config_version;
};

} // namespace wolf::config