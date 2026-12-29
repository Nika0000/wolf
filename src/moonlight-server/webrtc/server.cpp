#include <webrtc/endpoints.hpp>
#include <webrtc/server.hpp>

namespace wolf::webrtc {

constexpr int IO_THREADS = 4; // POST waits for the answer while other requests keep being served
// SDP offers are a few KiB, and pairing requests are unauthenticated: don't buffer whatever is sent
constexpr std::size_t MAX_REQUEST_SIZE = 64 * 1024;

template <class Server>
static void start(Server &server, const immer::box<state::AppState> &state, const Settings &settings) {
  server.config.port = settings.port;
  server.config.address = "0.0.0.0";
  server.config.thread_pool_size = IO_THREADS;
  server.config.max_request_streambuf_size = MAX_REQUEST_SIZE;

  auto streams = std::make_shared<immer::atom<immer::map<std::uint32_t, Stream>>>();
  register_endpoints(server, state, settings, streams);

  // The pairing handler (PIN page) that turns PairSignal into a PIN request lives in the Moonlight HTTP server
  server.start([&settings](unsigned short port) {
    logs::log(logs::info,
              "WebRTC signaling server listening on port: {} ({})",
              port,
              settings.plain_http ? "HTTP" : "HTTPS");
  });
}

void run_server(const immer::box<state::AppState> &state,
                const Settings &settings,
                const std::string &cert_file,
                const std::string &key_file) {
  if (settings.plain_http) {
    HttpServer server;
    start(server, state, settings);
  } else {
    HttpsServer server(cert_file, key_file, false);
    start(server, state, settings);
  }
}

} // namespace wolf::webrtc
