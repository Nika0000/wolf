#pragma once

#include <state/data-structures.hpp>
#include <string>
#include <webrtc/helpers.hpp>

namespace wolf::webrtc {

/**
 * Runs the browser (WebRTC) signaling server, it's separate from the Moonlight REST servers and the Unix socket API.
 * Blocks until the server stops: HTTPS with the given certificate, or plain HTTP if `settings.plain_http` is set.
 */
void run_server(const immer::box<state::AppState> &state,
                const Settings &settings,
                const std::string &cert_file,
                const std::string &key_file);

} // namespace wolf::webrtc
