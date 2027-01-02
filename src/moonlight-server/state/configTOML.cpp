#include <events/events.hpp>
#include <events/reflectors.hpp>
#include <fstream>
#include <gst/gstelementfactory.h>
#include <gst/gstregistry.h>
#include <platforms/hw.hpp>
#include <range/v3/view.hpp>
#include <regex>
#include <rfl/toml.hpp>
#include <state/config.hpp>
#include <vulkan-probe.hpp>

namespace state {

/**
 * A bit of magic here, it'll load up the default/config.toml via Cmake (look for `make_includable`)
 */
constexpr char const *default_toml =
#include "default/config.include.toml"

    ;

using namespace std::literals;
using namespace wolf::config;

void create_default(const std::string &source) {
  std::ofstream out_file;
  out_file.open(source);
  out_file << "# A unique identifier for this host" << std::endl;
  out_file << "uuid = \"" << gen_uuid() << "\"" << std::endl;
  out_file << default_toml;
  out_file.close();
}

static Encoder encoder_type(const GstEncoder &settings) {
  switch (utils::hash(settings.plugin_name)) {
  case (utils::hash("nvcodec")):
    return NVIDIA;
  case (utils::hash("vaapi")):
  case (utils::hash("va")):
    return VAAPI;
  case (utils::hash("vulkan")):
    return VULKAN;
  case (utils::hash("qsv")):
    return QUICKSYNC;
  case (utils::hash("applemedia")):
    return APPLE;
  case (utils::hash("x264")):
  case (utils::hash("x265")):
  case (utils::hash("aom")):
    return SOFTWARE;
  }
  logs::log(logs::warning, "Unrecognised Gstreamer plugin name: {}", settings.plugin_name);
  return UNKNOWN;
}

static bool is_available(const GPU_VENDOR &gpu_vendor,
                         std::string_view encoder_node,
                         std::string_view tech,
                         const GstEncoder &settings) {
  if (auto plugin = gst_registry_find_plugin(gst_registry_get(), settings.plugin_name.c_str())) {
    gst_object_unref(plugin);
    return std::all_of(
        settings.check_elements.begin(),
        settings.check_elements.end(),
        [settings, gpu_vendor, &encoder_node, tech](const auto &el_name) {
          auto encoder_vendor = encoder_type(settings);
          // The Vulkan elements register when ANY device in the system can encode the
          // codec, so on multi-GPU hosts they must be checked against the selected GPU
          // or they get picked for a GPU that cannot encode (e.g. no AV1 encode).
          if (encoder_vendor == VULKAN && !vulkan_probe::supports_video_encode(encoder_node, tech)) {
            logs::log(logs::debug,
                      "Skipping VULKAN {} encoder: the GPU behind {} cannot encode it",
                      tech,
                      encoder_node);
            return false;
          }
          // Is the selected GPU vendor compatible with the encoder?
          // (Particularly useful when using multiple GPUs, e.g. nvcodec might be available but user
          // wants to encode using the Intel GPU)
          if (encoder_vendor == NVIDIA && gpu_vendor != GPU_VENDOR::NVIDIA) {
            logs::log(logs::debug, "Skipping NVIDIA encoder, not a NVIDIA GPU ({})", (int)gpu_vendor);
          } else if (encoder_vendor == VAAPI && (gpu_vendor != GPU_VENDOR::INTEL && gpu_vendor != GPU_VENDOR::AMD)) {
            logs::log(logs::debug, "Skipping VAAPI encoder, not an Intel or AMD GPU ({})", (int)gpu_vendor);
          } else if (encoder_vendor == QUICKSYNC && gpu_vendor != GPU_VENDOR::INTEL) {
            logs::log(logs::debug, "Skipping QUICKSYNC encoder, not an Intel GPU ({})", (int)gpu_vendor);
          }
          // Can Gstreamer instantiate the element? This will only work if all the drivers are in place
          else if (auto el = gst_element_factory_make(el_name.c_str(), nullptr)) {
            gst_object_unref(el);
            return true;
          }

          return false;
        });
  }
  return false;
}

/**
 * GstVA registers the elements of the first VA device without a device suffix (ex: `vapostproc`) and the elements of
 * every other device with its render node in the name (ex: `varenderD129postproc`).
 * Returns the name of the element bound to the given render node, falling back to the unsuffixed one.
 */
static std::string get_va_element_name(std::string_view element, std::string_view render_node) {
  auto node_name = get_render_node_name(render_node);
  if (!node_name.empty()) {
    auto device_element = fmt::format("va{}{}", node_name, element);
    if (auto factory = gst_element_factory_find(device_element.c_str())) {
      gst_object_unref(factory);
      return device_element;
    }
  }
  return fmt::format("va{}", element);
}

void add_hdr_defaults(GstVideoCfg &video, const GstVideoCfg &defaults) {
  for (auto &[name, settings] : video.defaults) {
    auto builtin = defaults.defaults.find(name);
    if (!settings.video_params_hdr && builtin != defaults.defaults.end()) {
      settings.video_params_hdr = builtin->second.video_params_hdr;
    }
  }
  for (auto codec : {&GstVideoCfg::hevc_encoders, &GstVideoCfg::av1_encoders}) {
    const auto &builtins = defaults.*codec;
    for (auto &encoder : video.*codec) {
      auto builtin = std::find_if(builtins.begin(), builtins.end(), [&](const GstEncoder &other) {
        return other.plugin_name == encoder.plugin_name && other.check_elements == encoder.check_elements;
      });
      if (!encoder.encoder_pipeline_hdr && builtin != builtins.end()) {
        encoder.encoder_pipeline_hdr = builtin->encoder_pipeline_hdr;
      }
    }
  }
}

std::optional<GstEncoder> get_encoder(std::string_view tech,
                                      std::string_view encoder_node,
                                      const std::vector<GstEncoder> &encoders,
                                      const GPU_VENDOR &vendor) {
  auto default_is_available = std::bind(is_available, vendor, encoder_node, tech, std::placeholders::_1);
  auto encoder = std::find_if(encoders.begin(), encoders.end(), default_is_available);
  if (encoder != std::end(encoders)) {
    auto encoder_node_name = get_render_node_name(encoder_node);
    if (encoder_type(*encoder) == VAAPI && encoder_node_name != "renderD128") {
      auto possible_vaapi_plugin = fmt::format("va{}{}enc", encoder_node_name, tech);
      auto possible_encoder = GstEncoder{.plugin_name = encoder->plugin_name,
                                         .check_elements = {possible_vaapi_plugin, "vapostproc"},
                                         .video_params = encoder->video_params,
                                         .video_params_zero_copy = encoder->video_params_zero_copy,
                                         .encoder_pipeline = encoder->encoder_pipeline,
                                         .encoder_pipeline_hdr = encoder->encoder_pipeline_hdr};
      logs::log(logs::debug, "Checking if {} is available", possible_vaapi_plugin);
      if (is_available(vendor, encoder_node, tech, possible_encoder)) {
        auto unsuffixed = std::regex(fmt::format("va{}enc", tech));
        possible_encoder.encoder_pipeline =
            std::regex_replace(possible_encoder.encoder_pipeline, unsuffixed, possible_vaapi_plugin);
        if (auto hdr_pipeline = possible_encoder.encoder_pipeline_hdr) {
          possible_encoder.encoder_pipeline_hdr = std::regex_replace(*hdr_pipeline, unsuffixed, possible_vaapi_plugin);
        }
        logs::log(logs::info, "Detected multiple VAAPI capable devices, using {} encoder", possible_vaapi_plugin);
        return possible_encoder;
      }
    }
    if (encoder_type(*encoder) == NVIDIA && encoder_node_name != "renderD128") {
      // TODO: do the same trick for Nvidia and nvh265device{dev-number}enc we have to get that dev-number though..
    }
    logs::log(logs::info, "Using {} encoder: {}", tech, encoder->plugin_name);
    if (encoder_type(*encoder) == SOFTWARE) {
      logs::log(logs::warning, "Software {} encoder detected", tech);
    }
    return *encoder;
  }
  return std::nullopt;
}

struct HdrVideoSettings {
  std::string producer_buffer_caps;
  std::string video_params;
  std::string hevc_encoder;
  std::string av1_encoder;
};

static std::optional<std::string> encoder_element(const GstEncoder &encoder) {
  auto element = std::find_if(encoder.check_elements.begin(), encoder.check_elements.end(), [](const auto &name) {
    return name.ends_with("enc");
  });
  return element != encoder.check_elements.end() ? std::optional(*element) : std::nullopt;
}

static std::optional<std::string>
get_hdr_producer_caps(const GstEncoder &encoder, const std::string &render_node, const std::string &va_postproc) {
  switch (encoder_type(encoder)) {
  case VULKAN: {
    if (vulkan_probe::supports_10bit_encode(render_node, "h265")) {
      return "video/x-raw(memory:VulkanImage),format=P010_10LE";
    }
    logs::log(logs::warning, "HDR is not available: {} can't encode HEVC Main10 with Vulkan", render_node);
    break;
  }
  case VAAPI: {
    auto element = encoder_element(encoder);
    if (!element) {
      logs::log(logs::warning, "HDR is not available: no encoder in the check_elements of {}", encoder.plugin_name);
      break;
    }
    // The encoder rejects linear P010 (no modifier), and vapostproc has to import what the producer exports
    auto importable = gstreamer::get_dma_caps(va_postproc);
    auto encodable = gstreamer::get_dma_caps(*element);
    auto formats = encodable | //
                   ranges::views::filter([&importable](const std::string &format) {
                     return format.starts_with("P010:") &&
                            std::find(importable.begin(), importable.end(), format) != importable.end();
                   }) | //
                   ranges::to<std::vector>();
    if (!formats.empty()) {
      return fmt::format("video/x-raw(memory:DMABuf), drm-format={{{}}}", utils::join(formats, ","));
    }
    logs::log(logs::warning, "HDR is not available: {} and {} share no tiled P010 format", *element, va_postproc);
    break;
  }
  default: {
    logs::log(logs::warning, "HDR is not available with the {} encoder", encoder.plugin_name);
  }
  }
  return std::nullopt;
}

/* Older builds of the Vulkan encoder and some drivers only take 8-bit frames for AV1 */
static bool accepts_p010(const std::string &element) {
  auto factory = gst_element_factory_find(element.c_str());
  if (!factory) {
    return false;
  }
  auto caps = gst_caps_from_string("video/x-raw(ANY), format=P010_10LE");
  const bool accepted = gst_element_factory_can_sink_any_caps(factory, caps);
  gst_caps_unref(caps);
  gst_object_unref(factory);
  return accepted;
}

/** The AV1 pipeline of HDR sessions, which share the producers of the HEVC one. Empty when AV1 stays 8-bit */
static std::string get_av1_hdr_encoder(const GstEncoder &av1, const GstEncoder &hevc, const std::string &render_node) {
  if (av1.encoder_pipeline_hdr && encoder_type(av1) == encoder_type(hevc)) {
    auto element = encoder_element(av1);
    if (element && accepts_p010(*element) &&
        (encoder_type(av1) != VULKAN || vulkan_probe::supports_10bit_encode(render_node, "av1"))) {
      return *av1.encoder_pipeline_hdr;
    }
  }
  logs::log(logs::info, "AV1 HDR is not available with {}, HDR clients have to use HEVC", av1.plugin_name);
  return "";
}

/**
 * ID is used by Moonlight to uniquely identify the app.
 * We have to change it if we change something that will be displayed
 */
std::string generate_app_id(const BaseApp &app) {
  auto hash = utils::hash(app.icon_png_path.value_or("") + app.title);
  // Value must be truncated to signed 32-bit range due to client limitations
  return std::to_string(abs((int32_t)hash));
}

/* Browser (WebRTC) sinks: payload the encoded stream and hand it to the `wolf_webrtc` webrtcbin element */
static const std::string DEFAULT_WEBRTC_H264_SINK =
    "h264parse ! video/x-h264, stream-format=byte-stream, alignment=au !\n"
    "rtph264pay pt={video_pt} config-interval=-1 aggregate-mode=zero-latency mtu=1200 ! wolf_webrtc.";
static const std::string DEFAULT_WEBRTC_HEVC_SINK =
    "h265parse ! video/x-h265, stream-format=byte-stream, alignment=au !\n"
    "rtph265pay pt={video_pt} config-interval=-1 aggregate-mode=zero-latency mtu=1200 ! wolf_webrtc.";
static const std::string DEFAULT_WEBRTC_AV1_SINK =
    "av1parse ! rtpav1pay pt={video_pt} aggregate-mode=zero-latency mtu=1200 ! wolf_webrtc.";
static const std::string DEFAULT_WEBRTC_AUDIO_PIPELINE =
    "audioconvert ! audioresample ! audio/x-raw, rate=48000, channels=2 !\n"
    "opusenc bitrate=96000 frame-size=10 inband-fec=true ! rtpopuspay pt={audio_pt} ! wolf_webrtc.";

/* What reaches these is kept in memory by streaming::clip */
static const std::string CLIP_VIDEO_SINK = "appsink name=wolf_clip_video sync=false async=false";
static const std::string CLIP_AUDIO_SINK = "appsink name=wolf_clip_audio sync=false async=false";

/* Video params for apps that don't run the virtual compositor while the Vulkan
 * encoders are selected: their zero-copy params start with vulkanscale over caps on
 * memory:VulkanImage, which a CPU-generated source can neither parse next to its
 * own caps filter nor negotiate from system memory. videoconvertscale
 * adapts the format and the session resolution in the raw domain and
 * vulkanupload allocates the joint multi-planar NV12 image with
 * VIDEO_ENCODE_SRC usage the Vulkan encoders require (it honors their
 * allocation query). The {width}/{height} placeholders are substituted at
 * session time together with the rest of the pipeline. */
static const std::string VULKAN_SOFTWARE_BRIDGE =
    "videoconvertscale !\nvulkanupload !\n"
    "video/x-raw(memory:VulkanImage), format=NV12, width={width}, height={height}, pixel-aspect-ratio=1/1";

std::shared_ptr<immer::atom<immer::vector<immer::box<events::App>>>>
parse_apps(const std::vector<BaseApp> &apps,
           const std::string &default_app_render_node,
           const std::string &default_gst_render_node,
           const BaseAppVideoOverride &default_video_settings,
           const std::string &h264_video_params,
           const std::string &hevc_video_params,
           const std::string &av1_video_params,
           const std::string &vulkan_software_bridge,
           const std::optional<HdrVideoSettings> &hdr_settings,
           const BaseAppAudioOverride &default_audio_settings,
           const GstWebRTCCfg &webrtc_settings,
           const std::optional<GstClipCfg> &clip_settings,
           SessionsAtoms running_sessions,
           const std::shared_ptr<events::EventBusType> &ev_bus) {

  auto parsed_apps =
      apps |                                             //
      ranges::views::transform([&](const BaseApp &app) { //
        auto app_render_node = app.render_node.value_or(default_app_render_node);
        if (app_render_node != default_gst_render_node) {
          logs::log(logs::warning,
                    "App {} render node ({}) doesn't match the default GPU ({})",
                    app.title,
                    app_render_node,
                    default_gst_render_node);
          // TODO: allow user to override gst_render_node
        }
        auto app_video_settings = app.video.value_or(default_video_settings);
        auto app_audio_settings = app.audio.value_or(default_audio_settings);

        /* Apps that don't run the virtual compositor feed their own (CPU generated)
         * frames into the encoder. The Vulkan zero-copy params start with vulkanscale
         * over caps on memory:VulkanImage, which such a source can neither parse next
         * to its own caps filter nor negotiate from system memory: bridge them with
         * videoconvertscale + vulkanupload, which allocates the joint multi-planar
         * NV12 image with VIDEO_ENCODE_SRC usage the Vulkan encoders require. An
         * explicit per-app video_params override still wins. */
        auto bridge_needed = !app.start_virtual_compositor.value_or(true) && !vulkan_software_bridge.empty();
        auto app_video_params =
            app_video_settings.video_params.value_or(bridge_needed ? vulkan_software_bridge : h264_video_params);

        auto h264_gst_pipeline = fmt::format(
            "{} !\n{} !\n{} !\n{}", //
            app_video_settings.source.value_or(default_video_settings.source.value()),
            app_video_params,
            app_video_settings.h264_encoder.value_or(default_video_settings.h264_encoder.value()),
            app_video_settings.sink.value_or(default_video_settings.sink.value()));

        auto hevc_gst_pipeline =
            default_video_settings.hevc_encoder.has_value()
                ? fmt::format("{} !\n{} !\n{} !\n{}", //
                              app_video_settings.source.value_or(default_video_settings.source.value()),
                              app_video_settings.video_params.value_or(bridge_needed ? vulkan_software_bridge
                                                                                     : hevc_video_params),
                              app_video_settings.hevc_encoder.value_or(default_video_settings.hevc_encoder.value()),
                              app_video_settings.sink.value_or(default_video_settings.sink.value()))
                : "";

        auto av1_gst_pipeline =
            default_video_settings.av1_encoder.has_value()
                ? fmt::format("{} !\n{} !\n{} !\n{}", //
                              app_video_settings.source.value_or(default_video_settings.source.value()),
                              app_video_settings.video_params.value_or(bridge_needed ? vulkan_software_bridge
                                                                                     : av1_video_params),
                              app_video_settings.av1_encoder.value_or(default_video_settings.av1_encoder.value()),
                              app_video_settings.sink.value_or(default_video_settings.sink.value()))
                : "";

        auto opus_gst_pipeline = fmt::format(
            "{} !\n{} !\n{} !\n{}", //
            app_audio_settings.source.value_or(default_audio_settings.source.value()),
            app_audio_settings.audio_params.value_or(default_audio_settings.audio_params.value()),
            app_audio_settings.opus_encoder.value_or(default_audio_settings.opus_encoder.value()),
            app_audio_settings.sink.value_or(default_audio_settings.sink.value()));

        /* Same source, video params and encoder as the Moonlight pipelines, only the sink differs */
        auto webrtc_video_pipeline = [&](bool available,
                                         const std::string &params,
                                         const std::string &encoder,
                                         const std::string &sink) -> std::string {
          return available ? fmt::format("{} !\n{} !\n{} !\n{}",
                                         app_video_settings.source.value_or(default_video_settings.source.value()),
                                         app_video_settings.video_params.value_or(bridge_needed ? vulkan_software_bridge
                                                                                                : params),
                                         encoder,
                                         sink)
                           : "";
        };
        auto h264_webrtc_gst_pipeline = webrtc_video_pipeline(
            true,
            h264_video_params,
            app_video_settings.h264_encoder.value_or(default_video_settings.h264_encoder.value()),
            webrtc_settings.h264_video_sink.value_or(DEFAULT_WEBRTC_H264_SINK));
        auto hevc_webrtc_gst_pipeline = webrtc_video_pipeline(
            default_video_settings.hevc_encoder.has_value(),
            hevc_video_params,
            app_video_settings.hevc_encoder.value_or(default_video_settings.hevc_encoder.value_or("")),
            webrtc_settings.hevc_video_sink.value_or(DEFAULT_WEBRTC_HEVC_SINK));
        auto av1_webrtc_gst_pipeline = webrtc_video_pipeline(
            default_video_settings.av1_encoder.has_value(),
            av1_video_params,
            app_video_settings.av1_encoder.value_or(default_video_settings.av1_encoder.value_or("")),
            webrtc_settings.av1_video_sink.value_or(DEFAULT_WEBRTC_AV1_SINK));
        auto opus_webrtc_gst_pipeline = fmt::format(
            "{} !\n{}",
            app_audio_settings.source.value_or(default_audio_settings.source.value()),
            webrtc_settings.audio_pipeline.value_or(DEFAULT_WEBRTC_AUDIO_PIPELINE));

        // A per app video_params or hevc_encoder is written for 8-bit frames
        auto support_hdr = hdr_settings && app.start_virtual_compositor.value_or(true) &&
                           !(app.video && (app.video->video_params || app.video->hevc_encoder));
        const auto hevc_hdr_encoder = hdr_settings ? hdr_settings->hevc_encoder : "";
        const auto av1_hdr_encoder = hdr_settings ? hdr_settings->av1_encoder : "";
        auto hdr_video_params = hdr_settings ? hdr_settings->video_params : "";
        if (bridge_needed) {
          hdr_video_params = fmt::format("{} !\n{}", vulkan_software_bridge, hdr_video_params);
        }
        // Moonlight picks a 10-bit codec from the server's codec mask, so any app can be asked for one
        auto hdr_pipeline = [&](const std::string &encoder, const std::string &sink) -> std::string {
          if (encoder.empty()) {
            return "";
          }
          return fmt::format("{} !\n{} !\n{} !\n{}",
                             app_video_settings.source.value_or(default_video_settings.source.value()),
                             hdr_video_params,
                             encoder,
                             sink);
        };
        const auto default_sink = app_video_settings.sink.value_or(default_video_settings.sink.value());
        auto hevc_hdr_gst_pipeline = hdr_pipeline(hevc_hdr_encoder, default_sink);
        auto hevc_hdr_webrtc_gst_pipeline =
            hdr_pipeline(hevc_hdr_encoder, webrtc_settings.hevc_video_sink.value_or(DEFAULT_WEBRTC_HEVC_SINK));
        auto av1_hdr_gst_pipeline = hdr_pipeline(av1_hdr_encoder, default_sink);
        auto av1_hdr_webrtc_gst_pipeline =
            hdr_pipeline(av1_hdr_encoder, webrtc_settings.av1_video_sink.value_or(DEFAULT_WEBRTC_AV1_SINK));

        // Square pixels, not every player honours other ones
        auto clip_pipeline = [&](const std::string &params, const std::string &encoder) {
          return fmt::format("{} !\nvideorate max-rate={{fps}} !\n{} !\n"
                             "capsfilter caps=\"video/x-raw(ANY), pixel-aspect-ratio=1/1\" !\n{} !\n{}",
                             app_video_settings.source.value_or(default_video_settings.source.value()),
                             params,
                             encoder,
                             CLIP_VIDEO_SINK);
        };
        auto h264_clip_gst_pipeline =
            clip_settings ? clip_pipeline(app_video_params,
                                          clip_settings->h264_encoder.value_or(app_video_settings.h264_encoder.value_or(
                                              default_video_settings.h264_encoder.value())))
                          : "";
        // HDR frames need a 10-bit codec, the H.264 clip encoder can't take them
        auto hevc_hdr_clip_gst_pipeline =
            clip_settings && hdr_settings ? clip_pipeline(hdr_video_params, hevc_hdr_encoder) : "";
        auto opus_clip_gst_pipeline =
            clip_settings
                ? fmt::format("{} !\n{} !\n{} !\n{}",
                              app_audio_settings.source.value_or(default_audio_settings.source.value()),
                              app_audio_settings.audio_params.value_or(default_audio_settings.audio_params.value()),
                              app_audio_settings.opus_encoder.value_or(default_audio_settings.opus_encoder.value()),
                              CLIP_AUDIO_SINK)
                : "";

        return immer::box<events::App>{
            events::App{.base = {.title = app.title,
                                 .id = generate_app_id(app),
                                 .support_hdr = support_hdr,
                                 .icon_png_path = app.icon_png_path},
                        .video_producer_buffer_caps = default_video_settings.producer_buffer_caps.value(),
                        .h264_gst_pipeline = h264_gst_pipeline,
                        .hevc_gst_pipeline = hevc_gst_pipeline,
                        .av1_gst_pipeline = av1_gst_pipeline,
                        .render_node = app_render_node,

                        .opus_gst_pipeline = opus_gst_pipeline,
                        .start_virtual_compositor = app.start_virtual_compositor.value_or(true),
                        .start_audio_server = app.start_audio_server.value_or(true),
                        .runner = get_runner(app.runner, ev_bus),
                        .h264_webrtc_gst_pipeline = h264_webrtc_gst_pipeline,
                        .hevc_webrtc_gst_pipeline = hevc_webrtc_gst_pipeline,
                        .av1_webrtc_gst_pipeline = av1_webrtc_gst_pipeline,
                        .opus_webrtc_gst_pipeline = opus_webrtc_gst_pipeline,
                        .h264_clip_gst_pipeline = h264_clip_gst_pipeline,
                        .opus_clip_gst_pipeline = opus_clip_gst_pipeline,
                        .hdr_producer_buffer_caps = support_hdr ? hdr_settings->producer_buffer_caps : "",
                        .hevc_hdr_gst_pipeline = hevc_hdr_gst_pipeline,
                        .hevc_hdr_webrtc_gst_pipeline = hevc_hdr_webrtc_gst_pipeline,
                        .hevc_hdr_clip_gst_pipeline = hevc_hdr_clip_gst_pipeline,
                        .av1_hdr_gst_pipeline = av1_hdr_gst_pipeline,
                        .av1_hdr_webrtc_gst_pipeline = av1_hdr_webrtc_gst_pipeline}};
      }) |                                                  //
      ranges::to<immer::vector<immer::box<events::App>>>(); //

  return std::make_shared<immer::atom<immer::vector<immer::box<events::App>>>>(parsed_apps);
}

Config load_or_default(const std::string &source,
                       const std::shared_ptr<events::EventBusType> &ev_bus,
                       SessionsAtoms running_sessions) {
  if (!file_exist(source)) {
    logs::log(logs::warning, "Unable to open config file: {}, creating one using defaults", source);
    create_default(source);
  }

  // First check the version of the config file
  auto base_cfg = rfl::toml::load<BaseConfig, rfl::DefaultIfMissing>(source).value();
  auto version = base_cfg.config_version.value_or(0);
  if (version <= 7) {
    logs::log(logs::warning, "Found old config file (v{}), migrating to v8", version);
    auto backup = source + ".v" + std::to_string(version) + ".old";
    std::filesystem::rename(source, backup);
    auto old_cfg = toml::parse_file(backup);
    create_default(source);
    auto new_cfg = toml::parse_file(source);
    new_cfg.insert_or_assign("hostname", old_cfg.at("hostname"));
    new_cfg.insert_or_assign("uuid", old_cfg.at("uuid"));
    new_cfg.insert_or_assign("paired_clients", old_cfg.at("paired_clients"));
    if (old_cfg.contains("profiles")) {
      new_cfg.insert_or_assign("profiles", old_cfg.at("profiles"));
    } else if (old_cfg.contains("apps")) {
      auto moonlight_profile = new_cfg["profiles"].as_array()->at(0).as_table();
      new_cfg.insert_or_assign(
          "profiles",
          toml::array{*moonlight_profile,
                      toml::table({{"id", "user"}, {"name", "User"}, {"apps", old_cfg.at("apps")}})});
    }
    // The encoder settings are reset to the new defaults on purpose, these two sections are the user's own
    for (auto section : {"webrtc", "clip"}) {
      if (auto settings = old_cfg["gstreamer"][section].as_table()) {
        new_cfg["gstreamer"].as_table()->insert_or_assign(section, *settings);
      }
    }
    std::ofstream out_file;
    out_file.open(source);
    if (!out_file.is_open()) {
      throw std::runtime_error("Failed to open config file for writing");
    }
    out_file << new_cfg;
    out_file.close();
    logs::log(logs::debug, "Migrated config from v{} to v8", version);
  }

  // Will throw if the config is invalid
  auto cfg = rfl::toml::load<WolfConfig, rfl::DefaultIfMissing>(source).value();

  auto default_gst_video_settings = cfg.gstreamer.video;
  auto default_gst_audio_settings = cfg.gstreamer.audio;
  if (default_gst_video_settings.default_source.find("name=interpipesrc") == std::string::npos) {
    logs::log(logs::debug, "Found interpipesrc without name, adding it");
    default_gst_video_settings.default_source =
        default_gst_video_settings.default_source.replace(0, 12, "interpipesrc name=interpipesrc_{}_video");
  }
  if (default_gst_audio_settings.default_source.find("name=interpipesrc") == std::string::npos) {
    logs::log(logs::debug, "Found interpipesrc without name, adding it");
    default_gst_audio_settings.default_source =
        default_gst_audio_settings.default_source.replace(0, 12, "interpipesrc name=interpipesrc_{}_audio");
  }

  // A config written before HDR has none of its settings, the file is left as it is
  if (default_gst_video_settings.hdr.value_or(false)) {
    auto builtin = rfl::toml::read<WolfConfig, rfl::DefaultIfMissing>(default_toml).value();
    add_hdr_defaults(default_gst_video_settings, builtin.gstreamer.video);
  }

  auto default_gst_encoder_settings = default_gst_video_settings.defaults;
  bool use_zero_copy = utils::get_env("WOLF_USE_ZERO_COPY", "") != std::string("FALSE");

  auto default_app_render_node = utils::get_env("WOLF_RENDER_NODE", "/dev/dri/renderD128");
  auto default_gst_render_node = utils::get_env("WOLF_ENCODER_NODE", default_app_render_node);
  auto vendor = get_vendor(default_gst_render_node);
  if (vendor == GPU_VENDOR::UNKNOWN) {
    logs::log(logs::warning, "Unable to detect GPU vendor, disabling zero copy pipeline.");
    use_zero_copy = false;
  }

  /* Producers are shared by every codec, so a GPU whose Vulkan encoder can't do Main10 has to use VA for all of them
   * to stream HDR */
  bool hdr_requested = default_gst_video_settings.hdr.value_or(false);
  bool vulkan_lacks_main10 = hdr_requested && (vendor == GPU_VENDOR::INTEL || vendor == GPU_VENDOR::AMD) &&
                             !vulkan_probe::supports_10bit_encode(default_gst_render_node, "h265");

  /* The Vulkan encoders only have a zero-copy path in Wolf: waylanddisplaysrc does
   * the RGBA to NV12 conversion and vulkanscale resizes the frame on the GPU when it
   * doesn't match the client's resolution, so there is no conversion segment to fall
   * back to. Without zero copy, drop them so CUDA/VA take over. */
  if (!use_zero_copy || vulkan_lacks_main10) {
    logs::log(logs::info,
              "{}: skipping the Vulkan encoders",
              use_zero_copy ? "No HEVC Main10 encode through Vulkan" : "Zero copy disabled");
    auto without_vulkan = [](std::vector<GstEncoder> encoders) {
      encoders.erase(std::remove_if(encoders.begin(),
                                    encoders.end(),
                                    [](const GstEncoder &encoder) { return encoder_type(encoder) == VULKAN; }),
                     encoders.end());
      return encoders;
    };
    default_gst_video_settings.h264_encoders = without_vulkan(default_gst_video_settings.h264_encoders);
    default_gst_video_settings.hevc_encoders = without_vulkan(default_gst_video_settings.hevc_encoders);
    default_gst_video_settings.av1_encoders = without_vulkan(default_gst_video_settings.av1_encoders);
  }

  /* Automatically pick the best encoders */
  auto h264_encoder = get_encoder("h264", default_gst_render_node, default_gst_video_settings.h264_encoders, vendor);
  if (!h264_encoder) {
    throw std::runtime_error(
        "Unable to find a compatible H.264 encoder, please check [[gstreamer.video.h264_encoders]] "
        "in your config.toml or your Gstreamer installation");
  }
  auto hevc_encoder = get_encoder("h265", default_gst_render_node, default_gst_video_settings.hevc_encoders, vendor);
  auto av1_encoder = get_encoder("av1", default_gst_render_node, default_gst_video_settings.av1_encoders, vendor);

  /* The producer buffer caps are shared by every codec and follow the H264 encoder:
   * when it feeds Vulkan images to the encoders, every other codec must encode those
   * too (no other encoder family consumes memory:VulkanImage). Rather than building a
   * broken pipeline, disable the mismatching codecs; clients fall back to H264/HEVC. */
  if (encoder_type(*h264_encoder) == VULKAN) {
    if (hevc_encoder && encoder_type(*hevc_encoder) != VULKAN) {
      logs::log(logs::warning, "Disabling HEVC: the H264 encoder uses Vulkan images, the HEVC encoder does not");
      hevc_encoder.reset();
    }
    if (av1_encoder && encoder_type(*av1_encoder) != VULKAN) {
      logs::log(logs::warning, "Disabling AV1: the H264 encoder uses Vulkan images, the AV1 encoder does not");
      av1_encoder.reset();
    }
  }

  /* Get paired clients */
  auto paired_clients =
      cfg.paired_clients                                                                                      //
      | ranges::views::transform([](const PairedClient &client) { return immer::box<PairedClient>{client}; }) //
      | ranges::to<immer::vector<immer::box<PairedClient>>>();

  auto default_base_video = BaseAppVideoOverride{.source = default_gst_video_settings.default_source,
                                                 .sink = default_gst_video_settings.default_sink,
                                                 .producer_buffer_caps = "video/x-raw"};
  auto default_base_audio = BaseAppAudioOverride{.source = default_gst_audio_settings.default_source,
                                                 .audio_params = default_gst_audio_settings.default_audio_params,
                                                 .opus_encoder = default_gst_audio_settings.default_opus_encoder,
                                                 .sink = default_gst_audio_settings.default_sink};

  auto webrtc_settings = cfg.gstreamer.webrtc.value_or(GstWebRTCCfg{});
  std::optional<GstClipCfg> clip_settings;
  if (cfg.gstreamer.clip && cfg.gstreamer.clip->enabled) {
    if (cfg.gstreamer.clip->duration_sec > 0) {
      clip_settings = cfg.gstreamer.clip;
    } else {
      logs::log(logs::error, "Clips are disabled, gstreamer.clip.duration_sec has to be positive");
    }
  }

  auto video_encoder = encoder_type(*h264_encoder);
  auto va_postproc = get_va_element_name("postproc", default_gst_render_node);
  if (use_zero_copy) {
    switch (video_encoder) {
    case NVIDIA: {
      default_base_video.producer_buffer_caps = "video/x-raw(memory:CUDAMemory)";
      break;
    }
    case VULKAN: {
      default_base_video.producer_buffer_caps = "video/x-raw(memory:VulkanImage),format=NV12";
      break;
    }
    case VAAPI:
    case QUICKSYNC: {
      // The DMA formats (and modifiers) are device specific: they have to come from the postproc bound to the
      // selected render node, otherwise the producer caps won't intersect with what the compositor can export.
      auto required_caps = gstreamer::get_dma_caps(va_postproc);
      logs::log(logs::debug, "Required DMA formats for {}: {}", va_postproc, required_caps);
      auto gst_caps = required_caps | //
                      ranges::views::remove_if([](const std::string &cap) {
                        // 8-bit producers, HDR ones get their caps from get_hdr_producer_caps
                        return cap.find("P010") != std::string::npos || cap.find("AR30") != std::string::npos ||
                               // We also remove formats that are padded with spaces since they need escaping
                               cap.find(" ") != std::string::npos;
                      }) | //
                      ranges::to<std::vector>();
      if (gst_caps.empty()) {
        logs::log(logs::warning,
                  "Unable to find any compatible DMA formats for {}, disabling zero copy pipeline.",
                  va_postproc);
        use_zero_copy = false;
      } else {
        default_base_video.producer_buffer_caps =
            fmt::format("video/x-raw(memory:DMABuf), drm-format={{{}}}", utils::join(gst_caps, ","));
      }
      break;
    }
    default: {
    }
    }
  }

  logs::log(logs::info,
            "Using {} pipeline on {} ({})",
            use_zero_copy ? "zero copy" : "legacy",
            get_vendor_name(vendor),
            default_gst_render_node);

  default_base_video.h264_encoder = h264_encoder.value().encoder_pipeline;
  if (hevc_encoder) {
    default_base_video.hevc_encoder = hevc_encoder.value().encoder_pipeline;
  } else {
    logs::log(logs::warning, "Unable to find an HEVC encoder, disabling it");
  }

  if (av1_encoder) {
    default_base_video.av1_encoder = av1_encoder.value().encoder_pipeline;
  } else {
    logs::log(logs::warning, "Unable to find an AV1 encoder, disabling it");
  }

  auto empty_enc = GstEncoderDefault{};
  auto default_h264 = utils::get_optional(default_gst_encoder_settings, h264_encoder.value_or(GstEncoder{}).plugin_name)
                          .value_or(empty_enc);
  auto default_hevc = utils::get_optional(default_gst_encoder_settings, hevc_encoder.value_or(GstEncoder{}).plugin_name)
                          .value_or(empty_enc);
  auto default_av1 = utils::get_optional(default_gst_encoder_settings, av1_encoder.value_or(GstEncoder{}).plugin_name)
                         .value_or(empty_enc);

  // The default video params use `vapostproc`, which is bound to the first VA device; when encoding on a different
  // device make sure that frames are processed (and allocated) on the same GPU as the encoder.
  auto bind_va_postproc = [&va_postproc](const std::string &params) {
    return std::regex_replace(params, std::regex(R"(\bvapostproc\b)"), va_postproc);
  };

  auto h264_video_params = bind_va_postproc(
      use_zero_copy ? h264_encoder->video_params_zero_copy.value_or(default_h264.video_params_zero_copy)
                    : h264_encoder->video_params.value_or(default_h264.video_params));

  std::string hevc_video_params;
  if (hevc_encoder) {
    hevc_video_params = bind_va_postproc(
        use_zero_copy ? hevc_encoder->video_params_zero_copy.value_or(default_hevc.video_params_zero_copy)
                      : hevc_encoder->video_params.value_or(default_hevc.video_params));
  }

  std::string av1_video_params;
  if (av1_encoder) {
    av1_video_params = bind_va_postproc(
        use_zero_copy ? av1_encoder->video_params_zero_copy.value_or(default_av1.video_params_zero_copy)
                      : av1_encoder->video_params.value_or(default_av1.video_params));
  }

  // Software encoders (x264/x265/...) have no default video_params: an empty string would leave a bare "! !" in the
  // pipeline (syntax error) and feed unconverted raw frames to the encoder. Use a generic CPU conversion instead.
  const std::string sw_video_params = "videoconvertscale !\n"
                                      "videorate !\n"
                                      "video/x-raw, width={width}, height={height}, framerate={fps}/1, format=I420,\n"
                                      "chroma-site={color_range}, colorimetry={color_space}";
  if (h264_video_params.empty())
    h264_video_params = sw_video_params;
  if (hevc_encoder && hevc_video_params.empty())
    hevc_video_params = sw_video_params;
  if (av1_encoder && av1_video_params.empty())
    av1_video_params = sw_video_params;

  std::optional<HdrVideoSettings> hdr_settings;
  if (hdr_requested) {
    if (!use_zero_copy) {
      logs::log(logs::warning, "HDR is not available without the zero copy pipeline");
    } else if (!hevc_encoder || !hevc_encoder->encoder_pipeline_hdr || !default_hevc.video_params_hdr) {
      logs::log(logs::warning,
                "HDR is not available: {} has no HDR pipeline, see encoder_pipeline_hdr and video_params_hdr",
                hevc_encoder ? hevc_encoder->plugin_name : "the missing HEVC encoder");
    } else if (encoder_type(*hevc_encoder) != encoder_type(*h264_encoder)) {
      logs::log(logs::warning, "HDR is not available: the HEVC and H.264 encoders can't share producers");
    } else if (auto caps = get_hdr_producer_caps(*hevc_encoder, default_gst_render_node, va_postproc)) {
      hdr_settings = HdrVideoSettings{
          .producer_buffer_caps = *caps,
          .video_params = bind_va_postproc(*default_hevc.video_params_hdr),
          .hevc_encoder = *hevc_encoder->encoder_pipeline_hdr,
          .av1_encoder = av1_encoder ? get_av1_hdr_encoder(*av1_encoder, *hevc_encoder, default_gst_render_node) : ""};
      logs::log(logs::info, "HDR is available, using {} to encode it", hevc_encoder->plugin_name);
    }
  }

  auto clients_atom = std::make_shared<immer::atom<PairedClientList>>(paired_clients);

  /* Get profiles, for each app defined will merge with default settings */
  auto profiles = cfg.profiles | //
                  ranges::views::transform([&](const Profile &profile) {
                    return events::Profile{
                        .id = profile.id,
                        .name = profile.name.value_or(""),
                        .icon_png_path = profile.icon_png_path.value_or(""),
                        .pin = profile.pin,
                        .apps = parse_apps(profile.apps,
                                           default_app_render_node,
                                           default_gst_render_node,
                                           default_base_video,
                                           h264_video_params,
                                           hevc_video_params,
                                           av1_video_params,
                                           encoder_type(*h264_encoder) == VULKAN ? VULKAN_SOFTWARE_BRIDGE : "",
                                           hdr_settings,
                                           default_base_audio,
                                           webrtc_settings,
                                           clip_settings,
                                           running_sessions,
                                           ev_bus)};
                  }) |
                  ranges::to<ProfilesList>();
  auto profiles_atom = std::make_shared<immer::atom<ProfilesList>>(profiles);

  return Config{.uuid = cfg.uuid,
                .hostname = cfg.hostname,
                .config_source = source,
                .support_hevc = hevc_encoder.has_value(),
                .support_av1 = av1_encoder.has_value() && encoder_type(*av1_encoder) != SOFTWARE,
                .support_hdr = hdr_settings.has_value(),
                .support_av1_hdr = hdr_settings && !hdr_settings->av1_encoder.empty(),
                .producer_buffer_caps = default_base_video.producer_buffer_caps.value(),
                .hdr_producer_buffer_caps = hdr_settings ? hdr_settings->producer_buffer_caps : "",
                .hdr_metadata = moonlight::control::hdr10_metadata(
                    std::clamp(default_gst_video_settings.hdr_max_luminance.value_or(1000), 1, 10000)),
                .clip = clip_settings,
                .paired_clients = clients_atom,
                .profiles = profiles_atom};
}

void pair(const Config &cfg, const PairedClient &client) {
  // Update CFG
  cfg.paired_clients->update([&client](const PairedClientList &paired_clients) {
    // Removing the client if already present (see: https://github.com/games-on-whales/wolf/issues/211)
    auto filtered_clients = paired_clients                                                     //
                            | ranges::views::filter([&client](auto paired_client) {            //
                                return get_client_id(*paired_client) != get_client_id(client); //
                              })                                                               //
                            | ranges::to<PairedClientList>();                                  //
    return filtered_clients.push_back(client);
  });

  // Update TOML
  auto tml = rfl::toml::load<WolfConfig, rfl::DefaultIfMissing>(cfg.config_source).value();
  tml.paired_clients.push_back(client);
  rfl::toml::save(cfg.config_source, tml);
}

void unpair(const Config &cfg, const PairedClient &client) {
  // Update CFG
  cfg.paired_clients->update([&client](const PairedClientList &paired_clients) {
    return paired_clients                                                     //
           | ranges::views::filter([&client](auto paired_client) {            //
               return get_client_id(*paired_client) != get_client_id(client); //
             })                                                               //
           | ranges::to<PairedClientList>();                                  //
  });

  // Update TOML
  auto tml = rfl::toml::load<WolfConfig, rfl::DefaultIfMissing>(cfg.config_source).value();
  tml.paired_clients.erase(
      std::remove_if(tml.paired_clients.begin(),
                     tml.paired_clients.end(),
                     [&client](const auto &v) { return get_client_id(v) == get_client_id(client); }),
      tml.paired_clients.end());
  rfl::toml::save(cfg.config_source, tml);
}

void update_client_settings(const Config &cfg, std::size_t client_id, const PairedClient &updated_client) {

  auto update_client_fn = [&](immer::box<PairedClient> client) -> immer::box<PairedClient> {
    if (get_client_id(client) == client_id) {
      return immer::box<PairedClient>(updated_client);
    }
    return client;
  };

  cfg.paired_clients->update([&](const PairedClientList &paired_clients) {
    return paired_clients |                             //
           ranges::views::transform(update_client_fn) | //
           ranges::to<PairedClientList>();
  });

  // Update the TOML file
  auto tml = rfl::toml::load<WolfConfig, rfl::DefaultIfMissing>(cfg.config_source).value();

  tml.paired_clients = tml.paired_clients |                         //
                       ranges::views::transform(update_client_fn) | //
                       ranges::to<std::vector<PairedClient>>();

  // Save back to file
  rfl::toml::save(cfg.config_source, tml);
}

void update_profiles(const Config &cfg, const ProfilesList &profiles) {
  cfg.profiles->store(profiles);

  auto tml = rfl::toml::load<WolfConfig, rfl::DefaultIfMissing>(cfg.config_source).value();
  tml.profiles = profiles | //
                 ranges::views::transform([](const immer::box<events::Profile> &p) {
                   return Profile{
                       .id = p->id,
                       .name = p->name,
                       .icon_png_path = p->icon_png_path,
                       .pin = p->pin,
                       .apps = p->apps->load().get() | //
                               ranges::views::transform([](const immer::box<events::App> &app) {
                                 return BaseApp{.title = app->base.title,
                                                .icon_png_path = app->base.icon_png_path,
                                                .render_node = app->render_node,
                                                .start_virtual_compositor = app->start_virtual_compositor,
                                                .start_audio_server = app->start_audio_server,
                                                .runner = app->runner->serialize()};
                               }) | //
                               ranges::to_vector,
                   };
                 }) | //
                 ranges::to_vector;
  rfl::toml::save(cfg.config_source, tml);
}

} // namespace state