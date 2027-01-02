#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

using Catch::Matchers::Equals;

#include <control/control.hpp>
#include <cstring>
#include <moonlight/control.hpp>
#include <state/sessions.hpp>
using namespace moonlight::control;

static std::string to_string(const ControlEncryptedPacket &packet) {
  return {(char *)&packet, packet.full_size()};
}

TEST_CASE("HDR mode packet", "CONTROL") {
  REQUIRE(crypto::str_to_hex(hdr_mode_packet(true, HDR10_METADATA)) ==
          "0E011B0001488A08393421AA9B9619FC08133D4240E8030100E80390019001");
  // A dim display caps the full frame luminance too
  REQUIRE(hdr10_metadata(300).max_full_frame_luminance == 300);
}

TEST_CASE("Control AES Encryption", "CONTROL") {
  // A bunch of packets taken from a real session

  std::string aes_key = "EDF04A215C4FBEA20934120C8480D855";

  SECTION("30 bytes") { // original packet: 01001A0000000000BF0EB6DA10E47C702EC8644EB87D9CF7B6FAC9FF75CA
    std::string payload = crypto::hex_to_str("020302000000");
    std::uint32_t seq = 0;
    auto encrypted_packet = *encrypt_packet(aes_key, seq, payload);
    REQUIRE_THAT(crypto::str_to_hex(to_string(encrypted_packet)),
                 Equals("01001A0000000000BF0EB6DA10E47C702EC8644EB87D9CF7B6FAC9FF75CA"));
    REQUIRE(boost::endian::little_to_native(encrypted_packet.seq) == seq);
    REQUIRE(boost::endian::little_to_native(encrypted_packet.header.length) ==
            sizeof(encrypted_packet.seq) + GCM_TAG_SIZE + payload.length());

    auto decrypted = decrypt_packet(encrypted_packet, aes_key);
    REQUIRE_THAT(decrypted, Equals(payload));
    REQUIRE_THAT(packet_type_to_str(((ControlPacket *)decrypted.data())->type), Equals("IDR_FRAME"));

    encrypted_packet.gcm_tag[0] ^= 1;
    REQUIRE_THROWS_AS(decrypt_packet(encrypted_packet, aes_key), std::runtime_error);
  }

  SECTION("29 bytes") { // original packet: 010019000100000021DBB8DC0590AF3A2B20BCE5A347DE31D366E5B9C5"
    std::string payload = crypto::hex_to_str("0703010000");
    std::uint32_t seq = 1;
    auto encrypted_packet = *encrypt_packet(aes_key, seq, payload);
    REQUIRE_THAT(crypto::str_to_hex(to_string(encrypted_packet)),
                 Equals("010019000100000021DBB8DC0590AF3A2B20BCE5A347DE31D366E5B9C5"));
    REQUIRE(boost::endian::little_to_native(encrypted_packet.seq) == seq);
    REQUIRE(boost::endian::little_to_native(encrypted_packet.header.length) ==
            sizeof(encrypted_packet.seq) + GCM_TAG_SIZE + payload.length());

    auto decrypted = decrypt_packet(encrypted_packet, aes_key);
    REQUIRE_THAT(decrypted, Equals(payload));
    REQUIRE_THAT(packet_type_to_str(((ControlPacket *)decrypted.data())->type), Equals("START_B"));
  }

  SECTION("36 bytes") { // original packet: 0100200002000000220722FBADED58A03F2E8898F0F1DCB7C93F6235590618E4186AD990
    std::string payload = crypto::hex_to_str("000208000400000000000000");
    std::uint32_t seq = 2;
    auto encrypted_packet = *encrypt_packet(aes_key, seq, payload);
    REQUIRE_THAT(crypto::str_to_hex(to_string(encrypted_packet)),
                 Equals("0100200002000000220722FBADED58A03F2E8898F0F1DCB7C93F6235590618E4186AD990"));
    REQUIRE(boost::endian::little_to_native(encrypted_packet.seq) == seq);
    REQUIRE(boost::endian::little_to_native(encrypted_packet.header.length) ==
            sizeof(encrypted_packet.seq) + GCM_TAG_SIZE + payload.length());

    auto decrypted = decrypt_packet(encrypted_packet, aes_key);
    REQUIRE_THAT(decrypted, Equals(payload));
    REQUIRE_THAT(packet_type_to_str(((ControlPacket *)decrypted.data())->type), Equals("PERIODIC_PING"));
  }

  SECTION("46 bytes") { // original packet:
                        // 01002A00060000005A4D999FB2542F85BDD39D99F77EB825254569D2C04E21241B5CEC01BD3F93129718ECC1F153
    std::string payload = crypto::hex_to_str("060212000000000E05000000033400C00000059F0329");
    std::uint32_t seq = 6;
    auto encrypted_packet = *encrypt_packet(aes_key, seq, payload);
    REQUIRE_THAT(
        crypto::str_to_hex(to_string(encrypted_packet)),
        Equals("01002A00060000005A4D999FB2542F85BDD39D99F77EB825254569D2C04E21241B5CEC01BD3F93129718ECC1F153"));
    REQUIRE(boost::endian::little_to_native(encrypted_packet.seq) == seq);
    REQUIRE(boost::endian::little_to_native(encrypted_packet.header.length) ==
            sizeof(encrypted_packet.seq) + GCM_TAG_SIZE + payload.length());

    auto decrypted = decrypt_packet(encrypted_packet, aes_key);
    REQUIRE_THAT(decrypted, Equals(payload));
    REQUIRE_THAT(packet_type_to_str(((ControlPacket *)decrypted.data())->type), Equals("INPUT_DATA"));
  }
}

TEST_CASE("Control decrypt reads only the received packet", "CONTROL") {
  std::string aes_key = "EDF04A215C4FBEA20934120C8480D855";
  std::string payload = crypto::hex_to_str("020302000000");

  SECTION("Any GCM tag, with or without NUL bytes, decrypts") {
    bool tested_nul_tag = false;
    for (std::uint32_t seq = 0; seq < 256; seq++) {
      auto encrypted = encrypt_packet(aes_key, seq, payload);
      tested_nul_tag |= std::string_view{encrypted->gcm_tag, GCM_TAG_SIZE}.find('\0') != std::string_view::npos;

      // ENet hands us a heap buffer of exactly the received size: under ASan any read past it aborts
      auto size = encrypted->full_size();
      auto received = std::make_unique<char[]>(size);
      std::memcpy(received.get(), encrypted.get(), size);
      auto &packet = *(ControlEncryptedPacket *)received.get();

      REQUIRE(packet.fits_in(size));
      REQUIRE_THAT(decrypt_packet(packet, aes_key), Equals(payload));
    }
    REQUIRE(tested_nul_tag);
  }

  SECTION("Packets shorter than their header claims are rejected") {
    auto encrypted = encrypt_packet(aes_key, 0, payload);
    auto size = encrypted->full_size();
    REQUIRE(encrypted->fits_in(size));
    REQUIRE_FALSE(encrypted->fits_in(size - 1));
    REQUIRE_FALSE(encrypted->fits_in(sizeof(ControlPacket)));

    encrypted->header.length = boost::endian::native_to_little<std::uint16_t>(sizeof(std::uint32_t) + GCM_TAG_SIZE - 1);
    REQUIRE_FALSE(encrypted->fits_in(size));
  }

  SECTION("Payloads too short for their own ControlPacket header are rejected") {
    // They'd decrypt to fewer bytes than the ControlPacket type that is read from them
    for (auto short_payload : {std::string_view{}, std::string_view{"\x01", 1}, std::string_view{"\x01\x02\x03", 3}}) {
      auto encrypted = encrypt_packet(aes_key, 0, short_payload);
      REQUIRE_FALSE(encrypted->fits_in(encrypted->full_size()));
    }
    auto smallest = encrypt_packet(aes_key, 0, std::string_view{"\x01\x02\x03\x04", 4});
    REQUIRE(smallest->fits_in(smallest->full_size()));
  }
}

TEST_CASE("control joypad input packets") {
  std::string payload =
      crypto::hex_to_str("060222000000001E0C0000001A000000010014000010000000000000000000009C0000005500");

  auto input_data = (pkts::CONTROLLER_MULTI_PACKET *)payload.data();
  auto pressed_btns = input_data->button_flags | (input_data->buttonFlags2 << 16);

  REQUIRE(input_data->type == pkts::CONTROLLER_MULTI);
  REQUIRE(input_data->active_gamepad_mask == 1);
  REQUIRE(pressed_btns & pkts::CONTROLLER_BTN::A);
}

TEST_CASE("HDR mode follows the producer of the session on connect and on switch", "CONTROL") {
  using namespace wolf::core;
  const std::string aes_key = "EDF04A215C4FBEA20934120C8480D855";
  const int port = 47123;
  control::init();

  events::StreamSession session{.aes_key = aes_key, .session_id = "1", .ip = "127.0.0.1", .hdr = true};
  session.enet_secret_payload = 42;
  session.producer_id->store("sdr-lobby");
  auto sessions = std::make_shared<immer::atom<immer::vector<events::StreamSession>>>(
      immer::vector<events::StreamSession>{session});
  auto lobbies = std::make_shared<immer::atom<immer::vector<events::Lobby>>>(
      immer::vector<events::Lobby>{events::Lobby{.id = "sdr-lobby",
                                                 .name = "test_lobby",
                                                 .started_by_profile_id = "test_profile",
                                                 .multi_user = true,
                                                 .stop_when_everyone_leaves = false}});
  auto event_bus = std::make_shared<events::EventBusType>();
  std::thread([sessions, lobbies, event_bus]() {
    // Nothing but the client wakes the server up, so only an immediate send can get through
    control::run_control(port, sessions, lobbies, event_bus, HDR10_METADATA, 20, std::chrono::minutes(1));
  }).detach();

  using client_host = std::unique_ptr<ENetHost, decltype(&enet_host_destroy)>;
  ENetEvent event;
  auto connect = [&]() {
    client_host client{enet_host_create(AF_INET, nullptr, 1, 1, 0, 0), enet_host_destroy};
    ENetAddress address;
    enet_address_set_host(&address, "127.0.0.1");
    enet_address_set_port(&address, port);
    auto peer = enet_host_connect(client.get(), &address, 1, session.enet_secret_payload);
    REQUIRE(enet_host_service(client.get(), &event, 2000) > 0);
    REQUIRE(event.type == ENET_EVENT_TYPE_CONNECT);
    return std::pair{std::move(client), peer};
  };
  // What the server sends next, empty when it sends nothing
  auto receive = [&](ENetHost *client) {
    for (int i = 0; i < 20; i++) {
      if (enet_host_service(client, &event, 100) > 0 && event.type == ENET_EVENT_TYPE_RECEIVE) {
        auto message = decrypt_packet(*(ControlEncryptedPacket *)event.packet->data, aes_key);
        enet_packet_destroy(event.packet);
        return message;
      }
    }
    return std::string{};
  };

  {
    auto [client, peer] = connect();
    REQUIRE(receive(client.get()).empty());
    enet_peer_disconnect_now(peer, 0);
  }

  session.producer_id->store(session.session_id);
  auto [client, peer] = connect();
  REQUIRE(receive(client.get()) == hdr_mode_packet(true, HDR10_METADATA));

  // Sent from this thread while the server is waiting for the client
  event_bus->fire_event(immer::box<events::SwitchStreamProducerEvents>(
      events::SwitchStreamProducerEvents{.session_id = session.session_id, .hdr = false}));
  enet_uint32 condition = ENET_SOCKET_WAIT_RECEIVE;
  REQUIRE(enet_socket_wait(client->socket, &condition, 200) == 0);
  REQUIRE(condition == ENET_SOCKET_WAIT_RECEIVE);
  REQUIRE(receive(client.get()) == hdr_mode_packet(false, HDR10_METADATA));
  enet_peer_disconnect_now(peer, 0);
}
