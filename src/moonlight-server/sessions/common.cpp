#include <immer/array_transient.hpp>
#include <immer/map_transient.hpp>
#include <immer/vector_transient.hpp>
#include <platforms/hw.hpp>
#include <sessions/common.hpp>
#include <sessions/handlers.hpp>

namespace wolf::core::sessions {

immer::vector<immer::box<events::EventBusHandlers>>
setup_runner_handlers(const immer::box<state::AppState> &app_state) {
  immer::vector_transient<immer::box<events::EventBusHandlers>> handlers;

  handlers.push_back(app_state->event_bus->register_handler<immer::box<events::DockerContainerCreated>>(
      [running = app_state->running_containers](const immer::box<events::DockerContainerCreated> &ev) {
        running->update([&ev](const auto &containers) { return containers.set(ev->container_id, ev->session_id); });
      }));

  handlers.push_back(app_state->event_bus->register_handler<immer::box<events::DockerContainerStopped>>(
      [running = app_state->running_containers](const immer::box<events::DockerContainerStopped> &ev) {
        running->update([&ev](const auto &containers) { return containers.erase(ev->container_id); });
      }));

  return handlers.persistent();
}

/** Whether the app's own config sets `name`, the variables that Wolf passes to a runner would override it */
static bool app_sets_env(const events::Runner &runner, std::string_view name) {
  auto config = runner.serialize();
  if (!rfl::holds_alternative<wolf::config::AppDocker>(config.variant())) {
    return false;
  }
  const auto &env = rfl::get<wolf::config::AppDocker>(config.variant()).env;
  return std::any_of(env.begin(), env.end(), [prefix = fmt::format("{}=", name)](const std::string &entry) {
    return entry.starts_with(prefix);
  });
}

/** Only Steam's image splits GAMESCOPE_MODE into flags, gamescope exits on the quoted value in the others */
static bool is_steam_image(const events::Runner &runner) {
  auto config = runner.serialize();
  if (!rfl::holds_alternative<wolf::config::AppDocker>(config.variant())) {
    return false;
  }
  const auto &image = rfl::get<wolf::config::AppDocker>(config.variant()).image;
  auto repository = std::string_view(image).substr(image.rfind('/') + 1);
  return repository.substr(0, repository.find_first_of(":@")) == "steam";
}

void start_runner(std::shared_ptr<events::Runner> runner,
                  std::shared_ptr<events::devices_atom_queue> plugged_devices_queue,
                  immer::box<RunnerArgs> args) {
  /* Setup devices paths */
  auto all_devices = immer::array_transient<std::string>();

  /* Setup mounted paths */
  immer::array_transient<std::pair<std::string, std::string>> mounted_paths;

  /* Setup environment paths */
  immer::map_transient<std::string, std::string> full_env;
  full_env.set("XDG_RUNTIME_DIR", args->xdg_runtime_dir);
  full_env.set("WOLF_SESSION_ID", args->session_id);

  auto pulse_sink_name = fmt::format("{}{}", VIRTUAL_SINK_PREFIX, args->session_id);
  auto audio_server_name = args->audio_server ? audio::get_server_name(args->audio_server->server) : "";
  // TODO: properly separate XDG_RUNTIME_DIR from <pulse socket path>
  // for example on my dev machine it's ${XDG_RUNTIME_DIR}/pulse/native
  // but we know that on our images it's ${XDG_RUNTIME_DIR}/pulse-socket so this should be fine..
  auto audio_server_on_host = std::filesystem::path(args->host->host_xdg_runtime_dir) /
                              std::filesystem::path(audio_server_name).filename();
  full_env.set("PULSE_SINK", pulse_sink_name);
  full_env.set("PULSE_SOURCE", pulse_sink_name + ".monitor");
  full_env.set("PULSE_SERVER", audio_server_name);
  mounted_paths.push_back({audio_server_on_host, audio_server_name});

  full_env.set("GAMESCOPE_WIDTH", std::to_string(args->video_settings.width));
  full_env.set("GAMESCOPE_HEIGHT", std::to_string(args->video_settings.height));
  full_env.set("GAMESCOPE_REFRESH", std::to_string(args->video_settings.refresh_rate));
  full_env.set("WOLF_VIDEO_BUFFER_CAPS", args->video_settings.video_producer_buffer_caps);
  if (args->video_settings.hdr.value_or(false)) {
    // Games only offer HDR with these
    if (!app_sets_env(*runner, "DXVK_HDR")) {
      full_env.set("DXVK_HDR", "1");
    }
    if (is_steam_image(*runner) && !app_sets_env(*runner, "GAMESCOPE_MODE")) {
      full_env.set("GAMESCOPE_MODE", "-b --hdr-enabled");
    }
  }

  if (auto w_display = args->wayland_display.get()) {
    auto socket_name = virtual_display::get_wayland_socket_name(*w_display);
    auto local_wayland_socket = std::filesystem::path(args->xdg_runtime_dir) / socket_name;
    auto host_wayland_socket = std::filesystem::path(args->host->host_xdg_runtime_dir) / socket_name;
    mounted_paths.push_back({host_wayland_socket, local_wayland_socket});
    full_env.set("WAYLAND_DISPLAY", socket_name);
  }

  /* Adding custom state folder */
  mounted_paths.push_back({args->app_host_state_folder, "/home/retro"});

  /* GPU specific adjustments */
  auto render_node = args->video_settings.runner_render_node;
  auto additional_devices = linked_devices(render_node);
  std::copy(additional_devices.begin(), additional_devices.end(), std::back_inserter(all_devices));

  auto gpu_vendor = get_vendor(render_node);
  if (gpu_vendor == NVIDIA) {
    if (auto driver_volume = utils::get_env("NVIDIA_DRIVER_VOLUME_NAME")) {
      logs::log(logs::info, "Mounting nvidia driver {}:/usr/nvidia", driver_volume);
      mounted_paths.push_back({driver_volume, "/usr/nvidia"});
    }
  } else if (gpu_vendor == INTEL) {
    full_env.set("INTEL_DEBUG", "norbc"); // see: https://github.com/games-on-whales/wolf/issues/50
  }

  full_env.set("PUID", std::to_string(args->client_settings->run_uid));
  full_env.set("PGID", std::to_string(args->client_settings->run_gid));

  // Add fake-udev and udev mounts
  mounted_paths.push_back(
      {std::filesystem::path(args->host->host_base_state_folder) / "fake-udev", "/usr/bin/fake-udev"});
  mounted_paths.push_back({std::filesystem::path(args->app_host_state_folder) / "udev", "/run/udev/"});

  /* Finally run the app, this will stop here until over */
  runner->run(args->session_id,
              args->app_local_state_folder,
              args->host->host_xdg_runtime_dir,
              plugged_devices_queue,
              all_devices.persistent(),
              mounted_paths.persistent(),
              full_env.persistent(),
              render_node);

  if (args->audio_server && args->audio_sink) {
    logs::log(logs::debug, "[STREAM_SESSION] Remove virtual audio sink");
    audio::delete_virtual_sink(args->audio_server->server, args->audio_sink);
  }
}

} // namespace wolf::core::sessions
