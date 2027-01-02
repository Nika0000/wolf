#include "core/input.hpp"
#include <control/control.hpp>
#include <control/input_handler.hpp>
#include <events/events.hpp>
#include <immer/box.hpp>
#include <mutex>
#include <state/sessions.hpp>
#include <sys/socket.h>

namespace control {

using namespace ranges;
using namespace moonlight::control;
using namespace wolf::core::events;

void free_host(ENetHost *host) {
  std::for_each(host->peers, host->peers + host->peerCount, [](ENetPeer &peer_ref) {
    ENetPeer *peer = &peer_ref;

    if (peer) {
      enet_peer_disconnect_now(peer, 0);
    }
  });

  enet_host_destroy(host);
}

using enet_host = std::unique_ptr<ENetHost, decltype(&free_host)>;
using enet_packet = std::unique_ptr<ENetPacket, decltype(&enet_packet_destroy)>;

bool init() {
  auto error_code = enet_initialize();
  if (error_code != 0) {
    logs::log(logs::error, "An error occurred while initializing Enet: {}.", error_code);
    return false;
  }
  return true;
}

enet_host create_host(std::string_view host, std::uint16_t port, std::size_t peers) {
  ENetAddress addr;
  enet_address_set_host(&addr, host.data());
  enet_address_set_port(&addr, port);

  auto enet_host = enet_host_create(AF_INET, &addr, peers, 0, 0, 0);
  if (enet_host == nullptr) {
    logs::log(logs::error, "An error occurred while trying to create an ENet server host.");
  }

  return {enet_host, free_host};
}

/**
 * The Moonlight fork of ENET doesn't include host and port as easily accessible parts of the struct,
 * we have to extract them manually
 */
std::pair<std::string /* ip */, int /* port */> get_ip(const sockaddr *const ip_addr) {
  char data[INET6_ADDRSTRLEN];

  auto family = ip_addr->sa_family;
  std::uint16_t port;
  if (family == AF_INET6) {
    inet_ntop(AF_INET6, &((sockaddr_in6 *)ip_addr)->sin6_addr, data, INET6_ADDRSTRLEN);
    port = ((sockaddr_in6 *)ip_addr)->sin6_port;
  }

  if (family == AF_INET) {
    inet_ntop(AF_INET, &((sockaddr_in *)ip_addr)->sin_addr, data, INET_ADDRSTRLEN);
    port = ((sockaddr_in *)ip_addr)->sin_port;
  }

  return {std::string{data}, port};
}

/* ENet isn't thread safe: `enet_mutex` is held around every call that touches the host */
bool send_packet(std::string_view payload, ENetPeer *peer, std::mutex &enet_mutex) {
  logs::log(logs::trace, "[ENET] Sending packet");
  auto packet = enet_packet_create(payload.data(), payload.size(), ENET_PACKET_FLAG_RELIABLE);
  std::lock_guard lock(enet_mutex);
  if (enet_peer_send(peer, 0, packet) < 0) {
    logs::log(logs::warning, "[ENET] Failed to send packet");
    enet_packet_destroy(packet);
    return false;
  }
  // The control thread may be waiting for the client, it would only send this once it wakes up
  enet_host_flush(peer->host);
  return true;
}

bool encrypt_and_send(std::string_view payload,
                      std::string_view aes_key,
                      immer::box<std::shared_ptr<ENetPeer>> connected_client,
                      std::mutex &enet_mutex) {
  if (auto enet_client = connected_client->get()) {
    try {
      auto encrypted = control::encrypt_packet(aes_key, 0, payload); // TODO: seq?
      return send_packet({(char *)encrypted.get(), encrypted->full_size()}, enet_client, enet_mutex);
    } catch (const std::runtime_error &e) {
      logs::log(logs::warning, "[ENET] Unable to encrypt outgoing packet: {}", e.what());
      return false;
    }
  } else {
    logs::log(logs::warning, "[ENET] Failed to send packet, client is not connected");
    return false;
  }
}

std::optional<events::StreamSession> get_current_session(const enet_clients_map &connected_clients,
                                                         const state::SessionsAtoms &running_sessions,
                                                         std::string_view client_ip,
                                                         const ENetEvent &enet_event) {
  if (enet_event.type == ENET_EVENT_TYPE_CONNECT) {
    // A new connection, we should check if there's a session that matches the current client
    for (const StreamSession &session : *running_sessions->load()) {
      if (session.transport == SessionTransport::MOONLIGHT && session.enet_secret_payload == enet_event.data) {
        return session;
      }
    }
    logs::log(logs::warning,
              "[ENET] Unable to find a session that matches the client secret {}, matching by IP",
              enet_event.data);
    for (const StreamSession &session : *running_sessions->load()) {
      if (session.transport == SessionTransport::MOONLIGHT && session.ip == client_ip) {
        return session;
      }
    }
  } else {
    // The connection has already been established, we'll check for a match in our connected client map
    if (auto client = connected_clients.find(enet_event.peer)) {
      return client->get();
    }
  }
  return std::nullopt;
}

bool has_connected_client(const enet_clients_map &connected_clients, const std::string &session_id) {
  return std::any_of(connected_clients.begin(), connected_clients.end(), [&session_id](const auto &client) {
    return client.second->session_id == session_id;
  });
}

std::shared_ptr<ENetPeer> to_shared_ptr(ENetPeer *peer) {
  return std::shared_ptr<ENetPeer>(peer, [](auto _peer) {
    // DO NOTHING, we don't want to free peer, the lifecycle is dictated by enet
  });
}

void run_control(int port,
                 const state::SessionsAtoms &running_sessions,
                 const std::shared_ptr<immer::atom<immer::vector<events::Lobby>>> &lobbies,
                 const std::shared_ptr<events::EventBusType> &event_bus,
                 const HdrMetadata &hdr_metadata,
                 int peers,
                 std::chrono::milliseconds timeout,
                 const std::string &host_ip) {

  enet_host host = create_host(host_ip, port, peers);
  logs::log(logs::info, "Control server started on port: {}", port);

  ENetEvent event;

  // Shared with the delayed pause threads, which may outlive this function
  auto connected_clients = std::make_shared<immer::atom<enet_clients_map>>();
  // Shared with the feedback callbacks of the input devices
  auto enet_mutex = std::make_shared<std::mutex>();

  auto send_to_session = [connected_clients, enet_mutex](std::string_view session_id, std::string_view plaintext) {
    const enet_clients_map clients = *connected_clients->load();
    for (auto &[peer, session] : clients) {
      if (session->session_id == session_id) {
        immer::box<std::shared_ptr<ENetPeer>> enet_client = {to_shared_ptr(peer)};
        encrypt_and_send(plaintext, session->aes_key, enet_client, *enet_mutex);
        return;
      }
    }
    logs::log(logs::debug, "[ENET] Client not found for session: {}", session_id);
  };

  auto stop_ev = event_bus->register_handler<immer::box<StopStreamEvent>>(
      [send_to_session](const immer::box<StopStreamEvent> &ev) {
        auto terminate_pkt = ControlTerminatePacket{};
        send_to_session(ev->session_id, {(char *)&terminate_pkt, sizeof(terminate_pkt)});
      });

  auto switch_ev = event_bus->register_handler<immer::box<SwitchStreamProducerEvents>>(
      [send_to_session, hdr_metadata](const immer::box<SwitchStreamProducerEvents> &ev) {
        send_to_session(ev->session_id, hdr_mode_packet(ev->hdr, hdr_metadata));
      });

  auto next_event = [&]() {
    std::lock_guard lock(*enet_mutex);
    return enet_host_service(host.get(), &event, 0) > 0;
  };

  while (true) {
    // Wait without the lock, so that other threads can send in the meantime
    enet_uint32 condition = ENET_SOCKET_WAIT_RECEIVE;
    enet_socket_wait(host->socket, &condition, timeout.count());
    while (next_event()) {
      auto [client_ip, client_port] = get_ip((sockaddr *)&event.peer->address.address);
      auto client_session = get_current_session(*connected_clients->load(), running_sessions, client_ip, event);
      if (client_session) {
        switch (event.type) {
        case ENET_EVENT_TYPE_NONE:
          break;
        case ENET_EVENT_TYPE_CONNECT:
          logs::log(logs::debug, "[ENET] connected client: {}:{}", client_ip, client_port);
          connected_clients->update([peer = event.peer, client_session](const enet_clients_map &m) {
            return m.set(peer, client_session.value());
          });
          event_bus->fire_event(
              immer::box<ResumeStreamEvent>(ResumeStreamEvent{.session_id = client_session->session_id}));
          // Moonlight starts every connection with HDR off
          if (state::is_producer_hdr(*client_session, lobbies->load())) {
            immer::box<std::shared_ptr<ENetPeer>> enet_client = {to_shared_ptr(event.peer)};
            encrypt_and_send(hdr_mode_packet(true, hdr_metadata), client_session->aes_key, enet_client, *enet_mutex);
          }
          break;
        case ENET_EVENT_TYPE_DISCONNECT:
          logs::log(logs::debug, "[ENET] disconnected client: {}:{}", client_ip, client_port);
          connected_clients->update([peer = event.peer](const enet_clients_map &m) { return m.erase(peer); });
          // Give a client that is reconnecting a moment before pausing its session
          std::thread([connected_clients, event_bus, session_id = client_session->session_id]() {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            if (!has_connected_client(*connected_clients->load(), session_id)) {
              event_bus->fire_event(immer::box<PauseStreamEvent>(PauseStreamEvent{.session_id = session_id}));
            }
          }).detach();
          break;
        case ENET_EVENT_TYPE_RECEIVE:
          enet_packet packet = {event.packet, enet_packet_destroy};

          if (packet->dataLength < sizeof(ControlPacket)) {
            logs::log(logs::warning, "[ENET] Dropping {} byte packet, too short for a header", packet->dataLength);
            break;
          }

          auto type = ((ControlPacket *)packet->data)->type;

          logs::log(logs::trace,
                    "[ENET] received {} of {} bytes from: {}:{} HEX: {}",
                    packet_type_to_str(type),
                    packet->dataLength,
                    client_ip,
                    client_port,
                    crypto::str_to_hex({(char *)packet->data, packet->dataLength}));

          if (type == ENCRYPTED) {
            try {
              auto enc_pkt = (ControlEncryptedPacket *)(packet->data);
              if (!enc_pkt->fits_in(packet->dataLength)) {
                logs::log(logs::warning,
                          "[ENET] Dropping {} byte encrypted packet, its header claims {} bytes",
                          packet->dataLength,
                          enc_pkt->full_size());
                break;
              }
              auto decrypted = decrypt_packet(*enc_pkt, client_session->aes_key);
              auto sub_type = ((ControlPacket *)decrypted.data())->type;

              logs::log(logs::trace,
                        "[ENET] decrypted sub_type: {} HEX: {}",
                        packet_type_to_str(sub_type),
                        crypto::str_to_hex(decrypted));

              if (sub_type == TERMINATION) {
                event_bus->fire_event(
                    immer::box<PauseStreamEvent>(PauseStreamEvent{.session_id = client_session->session_id}));
              } else if (sub_type == INPUT_DATA) {
                immer::box<std::shared_ptr<ENetPeer>> enet_client = {to_shared_ptr(event.peer)};
                ControlFeedbackFn send_feedback =
                    [enet_client, enet_mutex, aes_key = client_session->aes_key](std::string_view plaintext) {
                      encrypt_and_send(plaintext, aes_key, enet_client, *enet_mutex);
                    };
                handle_input(client_session.value(), send_feedback, (INPUT_PKT *)decrypted.data());
              } else if (sub_type == IDR_FRAME) {
                auto ev = IDRRequestEvent{.session_id = client_session->session_id};
                event_bus->fire_event(immer::box<IDRRequestEvent>{ev});
              }
            } catch (std::runtime_error &e) {
              logs::log(logs::warning, "[ENET] Unable to decrypt incoming packet: {}", e.what());
            }
          } else {
            logs::log(logs::warning,
                      "[ENET] Received unencrypted message: {} - {}",
                      packet_type_to_str(type),
                      crypto::str_to_hex({(char *)packet->data, packet->dataLength}));
          }
          break;
        }
      } else {
        logs::log(logs::warning, "[ENET] Received packet from unrecognised client {}:{}", client_ip, client_port);
        std::lock_guard lock(*enet_mutex);
        enet_peer_disconnect_now(event.peer, 0);
      }
    }
  }

  stop_ev.unregister();
  switch_ev.unregister();
}

} // namespace control
