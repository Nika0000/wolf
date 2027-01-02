#include <catch2/catch_test_macros.hpp>
#include <gst/gst.h>
#include <map>
#include <moonlight/control.hpp>
#include <moonlight/webrtc.hpp>
#include <regex>
#include <state/config.hpp>
#include <state/sessions.hpp>
#include <streaming/webrtc.hpp>
#include <webrtc/helpers.hpp>

TEST_CASE("WebRTC availability matches installed GStreamer elements", "[WEBRTC]") {
  gst_init(nullptr, nullptr);

#ifdef WOLF_WEBRTC_ENABLED
  bool installed = true;
  for (const auto *element : {"webrtcbin", "nicesrc", "dtlssrtpenc", "sctpenc"}) {
    auto factory = gst_element_factory_find(element);
    installed = installed && factory != nullptr;
    if (factory) {
      gst_object_unref(factory);
    }
  }
  REQUIRE(streaming::webrtc::is_available() == installed);
#else
  REQUIRE_FALSE(streaming::webrtc::is_available());
#endif
}

// Fixtures below come from MrCreativ3001/moonlight-common-rust@bf323482 (packet_tests.rs, offer.rs),
// see docs/modules/dev/pages/webrtc.adoc
using namespace moonlight::webrtc;
using Bytes = std::vector<std::uint8_t>;

static KeyBitmap keys_of(std::initializer_list<int> vks) {
  KeyBitmap keys{};
  for (auto vk : vks) {
    keys[(vk - 1) / 8] |= 1 << ((vk - 1) % 8);
  }
  return keys;
}

TEST_CASE("WebRTC offer attributes", "[WEBRTC]") {
  SECTION("parse_session fixture, defaults apply") {
    auto params = parse_offer("v=0\r\na=x-moonlight-app-id:12345\r\na=x-moonlight-mode:1920x1080x60\r\n"
                              "a=x-moonlight-bitrate:20000\r\na=x-moonlight-hdr:1\r\na=unknown:1\r\n");
    REQUIRE(params);
    REQUIRE(*params == OfferParams{12345, 1920, 1080, 60, 20000, true, true});
  }

  SECTION("serialize round trip with all attributes") {
    OfferParams full{1, 2560, 1440, 120, 50000, true, false, 1, 2, 42};
    REQUIRE(parse_offer(serialize_offer_attributes(full)) == full);
  }

  SECTION("missing required attribute") {
    REQUIRE_FALSE(parse_offer(""));
    REQUIRE_FALSE(parse_offer("a=x-moonlight-app-id:1\r\na=x-moonlight-mode:1x2x3\r\n"));
  }

  SECTION("malformed values") {
    std::string base = "a=x-moonlight-app-id:1\r\na=x-moonlight-mode:1920x1080x60\r\na=x-moonlight-bitrate:1\r\n";
    REQUIRE(parse_offer(base));
    REQUIRE_FALSE(parse_offer(base + "a=x-moonlight-hdr:true\r\n"));
    REQUIRE_FALSE(parse_offer(base + "a=x-moonlight-preferred-codec:-1\r\n"));
    REQUIRE_FALSE(parse_offer(base + "a=x-moonlight-host-id:4294967296\r\n"));
    REQUIRE_FALSE(parse_offer(std::regex_replace(base, std::regex("1920x1080x60"), "1920x1080")));
  }

  SECTION("answer attributes never carry line breaks") {
    REQUIRE(serialize_answer_attributes("Steam") == "a=x-moonlight-app-name:Steam\r\n");
    REQUIRE(serialize_answer_attributes("a\r\nb") == "a=x-moonlight-app-name:a  b\r\n");
    REQUIRE(serialize_answer_attributes("").empty());
  }
}

TEST_CASE("WebRTC data channel messages", "[WEBRTC]") {
  SECTION("WebState fixture") {
    Bytes msg = {0x01, 0x70, 0x22, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00,
                 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80};
    auto decoded = decode_message(msg);
    REQUIRE(std::holds_alternative<WebState>(decoded));
    auto state = std::get<WebState>(decoded);
    REQUIRE(state.sequence_number == 1);
    REQUIRE(state.keys == keys_of({0x25, 0x57, 256}));

    msg.push_back(0xFF); // trailing bytes are ignored
    REQUIRE(std::holds_alternative<WebState>(decode_message(msg)));
    msg.resize(37);
    REQUIRE(decode_message(msg) == Decoded{DecodeError::TRUNCATED});
  }

  SECTION("mouse button fixture is forwarded unchanged") {
    Bytes msg = {0x06, 0x02, 0x09, 0x00, 0x00, 0x00, 0x00, 0x05, 0x08, 0x00, 0x00, 0x00, 0x01};
    auto decoded = decode_message(msg);
    REQUIRE(std::holds_alternative<InputPacket>(decoded));
    REQUIRE(std::get<InputPacket>(decoded).bytes == msg);
  }

  SECTION("keyboard fixture") {
    Bytes msg =
        {0x06, 0x02, 0x0e, 0x00, 0x00, 0x00, 0x00, 0x0a, 0x03, 0x00, 0x00, 0x00, 0x00, 0x41, 0x00, 0x02, 0x00, 0x00};
    REQUIRE(std::holds_alternative<InputPacket>(decode_message(msg)));
    msg.pop_back();
    REQUIRE(decode_message(msg) == Decoded{DecodeError::LENGTH_MISMATCH});
  }

  SECTION("IDR request") {
    REQUIRE(std::holds_alternative<IdrRequest>(decode_message(Bytes{0x02, 0x03, 0x02, 0x00, 0x00, 0x00})));
  }

  SECTION("malformed input is rejected") {
    REQUIRE(decode_message({}) == Decoded{DecodeError::TRUNCATED});
    REQUIRE(decode_message(Bytes{0x06, 0x02, 0x00}) == Decoded{DecodeError::TRUNCATED});
    // outer length disagrees with the message size
    REQUIRE(decode_message(Bytes{0x06, 0x02, 0x20, 0x00, 0, 0, 0, 0, 0, 0, 0, 0}) ==
            Decoded{DecodeError::LENGTH_MISMATCH});
    // data_size disagrees with the message size
    REQUIRE(decode_message(Bytes{0x06, 0x02, 0x08, 0x00, 0, 0, 0, 0x20, 0x08, 0, 0, 0}) ==
            Decoded{DecodeError::LENGTH_MISMATCH});
    // mouse button without its button byte
    REQUIRE(decode_message(Bytes{0x06, 0x02, 0x08, 0x00, 0, 0, 0, 0x04, 0x08, 0, 0, 0}) ==
            Decoded{DecodeError::TRUNCATED});
    // unknown input type and unknown packet type
    REQUIRE(decode_message(Bytes{0x06, 0x02, 0x08, 0x00, 0, 0, 0, 0x04, 0x99, 0, 0, 0}) ==
            Decoded{DecodeError::UNSUPPORTED});
    REQUIRE(decode_message(Bytes{0x0b, 0x01, 0x00, 0x00}) == Decoded{DecodeError::UNSUPPORTED});
  }
}

TEST_CASE("WebState sequence numbers", "[WEBRTC]") {
  REQUIRE(is_newer_sequence(std::nullopt, 0));
  REQUIRE(is_newer_sequence(5, 6));
  REQUIRE_FALSE(is_newer_sequence(5, 5));
  REQUIRE_FALSE(is_newer_sequence(5, 4));
  REQUIRE(is_newer_sequence(0xFFFE, 1)); // wraparound
  REQUIRE(is_newer_sequence(5000, 100)); // large jump back is accepted
}

TEST_CASE("WebState diff", "[WEBRTC]") {
  // {type, key_code or button, modifiers}
  auto summary = [](const std::vector<InputPacket> &pkts) {
    std::vector<std::array<int, 3>> out;
    for (const auto &pkt : pkts) {
      auto type = pkt.bytes[8];
      if (type == 0x08 || type == 0x09) {
        out.push_back({type, pkt.bytes[12], 0});
      } else {
        out.push_back({type, pkt.bytes[13] | (pkt.bytes[14] << 8), pkt.bytes[15]});
      }
      REQUIRE(std::holds_alternative<InputPacket>(decode_message(pkt.bytes))); // every output is a valid input
    }
    return out;
  };
  using Out = std::vector<std::array<int, 3>>;

  REQUIRE(diff(keys_of({0x41}), keys_of({0x41})).empty());
  REQUIRE(summary(diff({}, keys_of({0x25, 0x57, 256}))) == Out{{3, 0x25, 0}, {3, 0x57, 0}, {3, 256, 0}});
  REQUIRE(summary(diff(keys_of({0x25, 0x57, 256}), keys_of({0x57}))) == Out{{4, 0x25, 0}, {4, 256, 0}});
  REQUIRE(summary(diff({}, keys_of({0xA2, 0x41}))) == Out{{3, 0x41, 2}, {3, 0xA2, 2}});
  REQUIRE(summary(diff(keys_of({0x11}), {})) == Out{{4, 0x11, 0}});
  REQUIRE(summary(diff({}, keys_of({0x01, 0x04, 0x02, 0x05, 0x06}))) ==
          Out{{8, 1, 0}, {8, 3, 0}, {8, 2, 0}, {8, 4, 0}, {8, 5, 0}});
  REQUIRE(summary(diff(keys_of({0x01}), {})) == Out{{9, 1, 0}});
  // all downs come before all ups
  REQUIRE(summary(diff(keys_of({0x41}), keys_of({0x42}))) == Out{{3, 0x42, 0}, {4, 0x41, 0}});
}

// The protocol helpers can't include control.hpp, so pin the sizes they hardcode
TEST_CASE("WebRTC input sizes match the INPUT_PKT structs", "[WEBRTC]") {
  using namespace moonlight::control::pkts;
  auto min_size = [](INPUT_TYPE type) {
    Bytes msg = {0x06, 0x02, 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < 4; i++) {
      msg.push_back((static_cast<std::uint32_t>(type) >> (8 * i)) & 0xFF);
    }
    // smallest size that decodes, found by growing the message
    for (std::size_t size = 12; size < 100; size++) {
      msg.resize(size, 0);
      msg[2] = (size - 4) & 0xFF;
      msg[7] = (size - 8) & 0xFF;
      if (std::holds_alternative<InputPacket>(decode_message(msg))) {
        return size;
      }
    }
    return std::size_t{0};
  };
  REQUIRE(min_size(MOUSE_MOVE_REL) == sizeof(MOUSE_MOVE_REL_PACKET));
  REQUIRE(min_size(MOUSE_MOVE_ABS) == sizeof(MOUSE_MOVE_ABS_PACKET));
  REQUIRE(min_size(MOUSE_BUTTON_PRESS) == sizeof(MOUSE_BUTTON_PACKET));
  REQUIRE(min_size(MOUSE_BUTTON_RELEASE) == sizeof(MOUSE_BUTTON_PACKET));
  REQUIRE(min_size(KEY_PRESS) == sizeof(KEYBOARD_PACKET));
  REQUIRE(min_size(KEY_RELEASE) == sizeof(KEYBOARD_PACKET));
  REQUIRE(min_size(MOUSE_SCROLL) == sizeof(MOUSE_SCROLL_PACKET));
  REQUIRE(min_size(MOUSE_HSCROLL) == sizeof(MOUSE_HSCROLL_PACKET));
  REQUIRE(min_size(TOUCH) == sizeof(TOUCH_PACKET));
  REQUIRE(min_size(PEN) == sizeof(PEN_PACKET));
  REQUIRE(min_size(CONTROLLER_MULTI) == sizeof(CONTROLLER_MULTI_PACKET));
  REQUIRE(min_size(CONTROLLER_ARRIVAL) == sizeof(CONTROLLER_ARRIVAL_PACKET));
  REQUIRE(min_size(CONTROLLER_TOUCH) == sizeof(CONTROLLER_TOUCH_PACKET));
  REQUIRE(min_size(CONTROLLER_MOTION) == sizeof(CONTROLLER_MOTION_PACKET));
  REQUIRE(min_size(CONTROLLER_BATTERY) == sizeof(CONTROLLER_BATTERY_PACKET));
  REQUIRE(min_size(HAPTICS) == sizeof(HAPTICS_PACKET));
  REQUIRE(min_size(UTF8_TEXT) == sizeof(INPUT_PKT) + 1);
}

// Hand-written after the shape of a Chrome offer
static const std::string CHROME_OFFER =
    "v=0\r\no=- 1 2 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\n"
    "m=audio 9 UDP/TLS/RTP/SAVPF 111 63\r\n"
    "a=rtpmap:111 opus/48000/2\r\na=fmtp:111 minptime=10;useinbandfec=1\r\na=rtpmap:63 red/48000/2\r\n"
    "m=video 9 UDP/TLS/RTP/SAVPF 96 97 98 99 100 101\r\n"
    "a=rtpmap:96 VP8/90000\r\n"
    "a=rtpmap:97 H264/90000\r\na=fmtp:97 level-asymmetry-allowed=1;packetization-mode=0;profile-level-id=42e01f\r\n"
    "a=rtpmap:98 H264/90000\r\na=fmtp:98 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f\r\n"
    "a=rtpmap:99 AV1/90000\r\n"
    "a=rtpmap:100 H265/90000\r\na=fmtp:100 level-id=93;profile-id=1\r\n"
    "a=rtpmap:101 rtx/90000\r\na=fmtp:101 apt=98\r\n";

TEST_CASE("WebRTC media selection", "[WEBRTC]") {
  CodecAvailability all{.h264 = true, .h265 = true, .av1 = true};

  SECTION("H264 needs packetization-mode=1") {
    auto selection = select_media(CHROME_OFFER, std::nullopt, CodecAvailability{});
    REQUIRE(selection == MediaSelection{VideoCodec::H264, 98, 111});
  }
  SECTION("best available codec wins without a preference") {
    REQUIRE(select_media(CHROME_OFFER, std::nullopt, all)->video == VideoCodec::AV1);
  }
  SECTION("preferred codec wins over the default order") {
    auto selection = select_media(CHROME_OFFER, 0x0001, all);
    REQUIRE(selection == MediaSelection{VideoCodec::H264, 98, 111});
    REQUIRE(select_media(CHROME_OFFER, 0x0100, all)->video_pt == 100);
  }
  SECTION("unavailable preferred codec falls back to an offered one") {
    REQUIRE(select_media(CHROME_OFFER, 0x10000, CodecAvailability{})->video == VideoCodec::H264);
  }
  SECTION("H265 Main10 is only picked for HDR") {
    const auto offer = std::regex_replace(CHROME_OFFER,
                                          std::regex("a=rtpmap:100 H265"),
                                          "a=rtpmap:102 H265/90000\r\na=fmtp:102 level-id=93;profile-id=2\r\n$&");
    CodecAvailability hdr{.h264 = true, .h265 = true, .av1 = true, .h265_main10 = true};
    REQUIRE(select_media(offer, std::nullopt, hdr) == MediaSelection{VideoCodec::H265, 102, 111, true});
    REQUIRE(select_media(offer, 0x0100, all) == MediaSelection{VideoCodec::H265, 100, 111});
    REQUIRE(select_media(offer, 0x10000, hdr)->video == VideoCodec::AV1);
    // No Main10 payload in the offer
    REQUIRE(select_media(CHROME_OFFER, 0x0100, hdr) == MediaSelection{VideoCodec::H265, 100, 111});
  }
  SECTION("AV1 is HDR when it can be encoded in 10-bit") {
    CodecAvailability hdr{.h264 = true, .h265 = true, .av1 = true, .av1_10bit = true};
    REQUIRE(select_media(CHROME_OFFER, std::nullopt, hdr) == MediaSelection{VideoCodec::AV1, 99, 111, true});
    REQUIRE(select_media(CHROME_OFFER, 0x0001, hdr) == MediaSelection{VideoCodec::H264, 98, 111});
  }
  SECTION("H265 without a profile-id is Main") {
    const auto offer = std::regex_replace(CHROME_OFFER, std::regex(";profile-id=1"), "");
    REQUIRE(select_media(offer, 0x0100, all) == MediaSelection{VideoCodec::H265, 100, 111});
  }
  SECTION("a Main10 payload is not used for an SDR stream") {
    const auto offer = std::regex_replace(CHROME_OFFER, std::regex("profile-id=1"), "profile-id=2");
    REQUIRE(select_media(offer, std::nullopt, {.h264 = true, .h265 = true})->video == VideoCodec::H264);
  }
  SECTION("offers without usable video or Opus are rejected") {
    auto no_h264_mode1 = std::regex_replace(CHROME_OFFER, std::regex("packetization-mode=1"), "packetization-mode=0");
    REQUIRE_FALSE(select_media(no_h264_mode1, std::nullopt, CodecAvailability{}));
    auto no_opus = std::regex_replace(CHROME_OFFER, std::regex("opus/48000/2"), "PCMU/8000");
    REQUIRE_FALSE(select_media(no_opus, std::nullopt, all));
  }
}

TEST_CASE("WebRTC trickle ICE fragments", "[WEBRTC]") {
  std::string frag = "a=ice-ufrag:abcd\r\na=ice-pwd:secret\r\nm=audio 9 RTP/AVP 0\r\na=mid:0\r\n"
                     "a=candidate:1 1 UDP 2122252543 192.168.1.2 50000 typ host\r\n"
                     "m=video 9 RTP/AVP 0\r\na=candidate:2 1 UDP 1686052607 1.2.3.4 50001 typ srflx\r\n"
                     "a=end-of-candidates\r\n";
  auto candidates = parse_trickle_candidates(frag);
  REQUIRE(candidates.size() == 2);
  REQUIRE(candidates[0] == TrickleCandidate{0, "candidate:1 1 UDP 2122252543 192.168.1.2 50000 typ host"});
  REQUIRE(candidates[1].mline_index == 1);

  REQUIRE(parse_trickle_candidates("a=candidate:3 1 UDP 1 1.1.1.1 1 typ host\n")[0].mline_index == 0);
  REQUIRE(parse_trickle_candidates("a=end-of-candidates\r\n").empty());
}

TEST_CASE("WebRTC pipeline description", "[WEBRTC]") {
  streaming::webrtc::PeerParams params{};
  params.session.session_id = "42";
  params.producer_id = "lobby1";
  params.offer = OfferParams{.app_id = 1, .width = 1280, .height = 720, .fps = 60, .bitrate_kbps = 6000};
  params.media = MediaSelection{VideoCodec::H264, 98, 111};
  params.video_pipeline = "interpipesrc name=interpipesrc_{session_id}_video listen-to={producer_id}_video ! "
                          "video/x-raw, width={width}, height={height} ! x264enc bitrate={bitrate} ! "
                          "rtph264pay pt={video_pt} ! wolf_webrtc.";
  params.audio_pipeline = "interpipesrc name=interpipesrc_{session_id}_audio listen-to={producer_id}_audio ! "
                          "rtpopuspay pt={audio_pt} ! wolf_webrtc.";

  auto pipeline = streaming::webrtc::build_pipeline(params);
  REQUIRE(pipeline.find("name=interpipesrc_42_video listen-to=lobby1_video") != std::string::npos);
  REQUIRE(pipeline.find("name=interpipesrc_42_audio listen-to=lobby1_audio") != std::string::npos);
  REQUIRE(pipeline.find("width=1280, height=720") != std::string::npos);
  REQUIRE(pipeline.find("rtph264pay pt=98") != std::string::npos);
  REQUIRE(pipeline.find("rtpopuspay pt=111") != std::string::npos);
  REQUIRE(pipeline.find("webrtcbin name=wolf_webrtc") != std::string::npos);

  params.video_pipeline = "{unknown_placeholder}";
  REQUIRE_THROWS(streaming::webrtc::build_pipeline(params));
}

TEST_CASE("WebRTC answer finalization", "[WEBRTC]") {
  std::string sdp = "v=0\r\ns=-\r\nt=0 0\r\nm=video 9 UDP/TLS/RTP/SAVPF 98\r\n"
                    "a=candidate:1 1 UDP 2122252543 172.17.0.2 50000 typ host\r\n"
                    "a=candidate:2 1 UDP 1686052607 1.2.3.4 50001 typ srflx raddr 172.17.0.2 rport 50001\r\n";

  auto answer = streaming::webrtc::finalize_answer(sdp, "Desktop", std::nullopt);
  REQUIRE(answer.find("a=x-moonlight-app-name:Desktop\r\n") < answer.find("m=video"));
  REQUIRE(answer.find("a=candidate:1") != std::string::npos);

  auto natted = streaming::webrtc::finalize_answer(sdp, "Desktop", std::string("203.0.113.7"));
  REQUIRE(natted.find("a=candidate:1 1 UDP 2122252543 203.0.113.7 50000 typ host\r\n") != std::string::npos);
  REQUIRE(natted.find("172.17.0.2 50000 typ host") != std::string::npos); // original is kept
  REQUIRE(natted.find("203.0.113.7 50001") == std::string::npos);         // only host candidates are copied
}

TEST_CASE("WebRTC browser tokens", "[WEBRTC]") {
  auto token = state::generate_web_token();
  REQUIRE(token.size() == 64);
  REQUIRE(token != state::generate_web_token());

  auto hash = state::hash_web_token(token);
  REQUIRE(hash.size() == 64);
  REQUIRE(hash != token);

  auto browser = wolf::config::PairedClient{.web_token_hash = hash};
  auto other_browser = wolf::config::PairedClient{.web_token_hash = state::hash_web_token(state::generate_web_token())};
  auto moonlight = wolf::config::PairedClient{.client_cert = "-----BEGIN CERTIFICATE-----"};

  SECTION("identity") {
    REQUIRE(state::get_client_id(browser) != state::get_client_id(other_browser));
    REQUIRE(state::get_client_id(browser) != state::get_client_id(moonlight));
    // Certificate clients keep their id
    REQUIRE(state::get_client_id(moonlight) == std::hash<std::string>{}(moonlight.client_cert));
  }

  SECTION("lookup") {
    state::Config cfg{.paired_clients = std::make_shared<immer::atom<state::PairedClientList>>(
                          state::PairedClientList{moonlight, other_browser, browser})};
    auto found = state::get_client_via_token(cfg, token);
    REQUIRE(found);
    REQUIRE(state::get_client_id(*found) == state::get_client_id(browser));
    REQUIRE_FALSE(state::get_client_via_token(cfg, state::generate_web_token()));
    REQUIRE_FALSE(state::get_client_via_token(cfg, ""));
    REQUIRE_FALSE(state::get_client_via_token(cfg, hash)); // the stored hash is not a credential
    // by-id lookup (Unix API) works for browser clients
    REQUIRE(state::get_client_by_id(cfg, std::to_string(state::get_client_id(browser))));
  }
}

TEST_CASE("WebRTC sessions created through the API", "[WEBRTC]") {
  auto token = state::generate_web_token();
  auto client = wolf::config::PairedClient{.web_token_hash = state::hash_web_token(token)};
  auto session = [](const wolf::config::PairedClient &owner, wolf::core::events::SessionTransport transport) {
    return wolf::core::events::StreamSession{.session_id = "api-session",
                                             .client_id = state::get_client_id(owner),
                                             .transport = transport};
  };
  using wolf::core::events::SessionTransport;

  SECTION("the session token resolves to the dummy client of its session") {
    immer::vector<wolf::core::events::StreamSession> sessions{session(client, SessionTransport::WEBRTC)};
    auto found = state::get_client_via_session_token(sessions, token);
    REQUIRE(found);
    REQUIRE(state::get_client_id(*found) == state::get_client_id(client));
    REQUIRE(state::get_session_by_client(sessions, *found)->session_id == "api-session");
  }

  SECTION("unknown tokens, the stored hash and empty tokens are rejected") {
    immer::vector<wolf::core::events::StreamSession> sessions{session(client, SessionTransport::WEBRTC)};
    REQUIRE_FALSE(state::get_client_via_session_token(sessions, state::generate_web_token()));
    REQUIRE_FALSE(state::get_client_via_session_token(sessions, *client.web_token_hash));
    REQUIRE_FALSE(state::get_client_via_session_token(sessions, ""));
  }

  SECTION("the token dies with its session") {
    REQUIRE_FALSE(state::get_client_via_session_token({}, token));
  }

  SECTION("moonlight sessions are not reachable from the browser server") {
    immer::vector<wolf::core::events::StreamSession> sessions{session(client, SessionTransport::MOONLIGHT)};
    REQUIRE_FALSE(state::get_client_via_session_token(sessions, token));
  }
}

TEST_CASE("WebRTC HTTP helpers", "[WEBRTC]") {
  using namespace wolf::webrtc;

  SECTION("pairing PIN") {
    REQUIRE(is_valid_pin("0042"));
    REQUIRE_FALSE(is_valid_pin(""));
    REQUIRE_FALSE(is_valid_pin("123"));
    REQUIRE_FALSE(is_valid_pin("12345"));
    REQUIRE_FALSE(is_valid_pin("12a4"));
  }

  SECTION("bearer") {
    REQUIRE(parse_bearer("Bearer abc") == "abc");
    REQUIRE(parse_bearer("bearer  abc") == "abc");
    REQUIRE_FALSE(parse_bearer("Bearer "));
    REQUIRE_FALSE(parse_bearer("Basic abc"));
    REQUIRE_FALSE(parse_bearer(""));
  }

  SECTION("cors") {
    REQUIRE(cors_allow_origin({}, "https://a.example").empty());
    REQUIRE(cors_allow_origin({"https://a.example"}, "https://a.example") == "https://a.example");
    REQUIRE(cors_allow_origin({"https://a.example"}, "https://b.example").empty());
    REQUIRE(cors_allow_origin({"*"}, "https://b.example") == "*");
    REQUIRE(cors_allow_origin({"*"}, "").empty());
  }

  SECTION("ICE link headers") {
    events::WebRTCIceConfig ice{.stun_server = "stun://stun.example.org:19302",
                                .turn_server = "turn://us%40er:pa\"ss@turn.example.org:3478"};
    auto links = ice_link_headers(ice);
    REQUIRE(links.size() == 2);
    REQUIRE(links[0] == "<stun:stun.example.org:19302>; rel=\"ice-server\"");
    REQUIRE(links[1] ==
            "<turn:turn.example.org:3478>; rel=\"ice-server\"; username=\"us@er\"; credential=\"pa\\\"ss\"");
    REQUIRE(ice_link_headers({}).empty());
    REQUIRE_FALSE(ice_link_header("not a url"));
  }

  SECTION("settings") {
    auto defaults = load_settings([](const char *) { return std::nullopt; });
    REQUIRE_FALSE(defaults.enabled);
    REQUIRE_FALSE(defaults.plain_http);
    REQUIRE(defaults.allowed_origins.empty());
    REQUIRE_FALSE(defaults.ice.udp_port_min);

    std::map<std::string, std::string> env = {{"WOLF_WEBRTC_ENABLED", "true"},
                                              {"WOLF_WEBRTC_PORT", "8080"},
                                              {"WOLF_WEBRTC_HTTP_ONLY", "true"},
                                              {"WOLF_WEBRTC_ALLOWED_ORIGINS", "https://a.example, https://b.example"},
                                              {"WOLF_WEBRTC_UDP_PORT_MIN", "50000"},
                                              {"WOLF_WEBRTC_UDP_PORT_MAX", "50100"},
                                              {"WOLF_WEBRTC_NAT_1TO1_IP", "203.0.113.7"}};
    auto get = [&env](const char *name) -> std::optional<std::string> {
      auto it = env.find(name);
      return it == env.end() ? std::nullopt : std::optional(it->second);
    };
    auto settings = load_settings(get);
    REQUIRE(settings.enabled);
    REQUIRE(settings.port == 8080);
    REQUIRE(settings.plain_http);
    REQUIRE(settings.allowed_origins == std::vector<std::string>{"https://a.example", "https://b.example"});
    REQUIRE(settings.ice.udp_port_min == 50000);
    REQUIRE(settings.ice.udp_port_max == 50100);
    REQUIRE(settings.ice.nat_1to1_ip == "203.0.113.7");

    env["WOLF_WEBRTC_UDP_PORT_MAX"] = "40000"; // inverted range
    env["WOLF_WEBRTC_PORT"] = "70000";         // out of range
    settings = load_settings(get);
    REQUIRE_FALSE(settings.ice.udp_port_min);
    REQUIRE(settings.port == defaults.port);
  }
}

#ifdef WOLF_WEBRTC_ENABLED
#include <atomic>
#include <chrono>
#include <future>
#include <gst/sdp/sdp.h>
#include <gst/webrtc/webrtc.h>
#include <thread>

struct LoopbackClient {
  GstElement *pipeline = nullptr;
  GstElement *webrtc = nullptr;
  std::atomic<int> video_packets = 0;
  std::atomic<int> audio_packets = 0;
  std::atomic<bool> control_channel = false;

  ~LoopbackClient() {
    if (pipeline) {
      gst_element_set_state(pipeline, GST_STATE_NULL);
      gst_object_unref(pipeline);
    }
  }
};

static GstPadProbeReturn count_buffers(GstPad *, GstPadProbeInfo *, gpointer data) {
  static_cast<std::atomic<int> *>(data)->fetch_add(1);
  return GST_PAD_PROBE_OK;
}

static void on_client_pad_added(GstElement *, GstPad *pad, gpointer data) {
  auto *client = static_cast<LoopbackClient *>(data);
  if (GST_PAD_DIRECTION(pad) != GST_PAD_SRC) {
    return;
  }
  auto caps = gst_pad_get_current_caps(pad);
  auto media = caps ? gst_structure_get_string(gst_caps_get_structure(caps, 0), "media") : nullptr;
  auto *counter = (media && std::string(media) == "audio") ? &client->audio_packets : &client->video_packets;
  if (caps) {
    gst_caps_unref(caps);
  }
  gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_buffers, counter, nullptr);

  auto *sink = gst_element_factory_make("fakesink", nullptr);
  g_object_set(sink, "async", FALSE, "sync", FALSE, nullptr);
  gst_bin_add(GST_BIN(client->pipeline), sink);
  gst_element_sync_state_with_parent(sink);
  gst_pad_link(pad, gst_element_get_static_pad(sink, "sink"));
}

static void on_client_data_channel(GstElement *, GObject *channel, gpointer data) {
  gchar *label = nullptr;
  g_object_get(channel, "label", &label, nullptr);
  if (label && std::string(label) == "moonlight.control") {
    static_cast<LoopbackClient *>(data)->control_channel = true;
  }
  g_free(label);
}

static std::string sdp_of_promise_reply(GstPromise *promise, const char *field) {
  auto reply = gst_promise_get_reply(promise);
  GstWebRTCSessionDescription *desc = nullptr;
  gst_structure_get(reply, field, GST_TYPE_WEBRTC_SESSION_DESCRIPTION, &desc, nullptr);
  auto text = gst_sdp_message_as_text(desc->sdp);
  std::string res = text;
  g_free(text);
  gst_webrtc_session_description_free(desc);
  return res;
}

static bool wait_for(const std::function<bool()> &cond, std::chrono::seconds timeout) {
  auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (cond()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return cond();
}

TEST_CASE("WebRTC loopback pipeline", "[WEBRTC][GSTPlugin]") {
  gst_init(nullptr, nullptr);
  for (const auto *element : {"webrtcbin",
                              "nicesrc",
                              "dtlssrtpenc",
                              "sctpenc",
                              "interpipesink",
                              "x264enc",
                              "opusenc",
                              "rtph264pay",
                              "rtpopuspay",
                              "videotestsrc",
                              "audiotestsrc"}) {
    auto factory = gst_element_factory_find(element);
    if (!factory) {
      SKIP("GStreamer element " << element << " is not installed");
    }
    gst_object_unref(factory);
  }

  // Producers, same names as the Moonlight ones
  GError *err = nullptr;
  auto producers = gst_parse_launch("videotestsrc is-live=true ! video/x-raw,width=320,height=240,framerate=30/1 ! "
                                    "interpipesink name=webrtc_test_video sync=false "
                                    "audiotestsrc is-live=true ! audio/x-raw,rate=48000,channels=2 ! "
                                    "interpipesink name=webrtc_test_audio sync=false",
                                    &err);
  REQUIRE(producers);
  gst_element_set_state(producers, GST_STATE_PLAYING);

  // The "browser": a recv-only webrtcbin, it offers H264 (98) and Opus (111)
  LoopbackClient client;
  client.pipeline = gst_pipeline_new("loopback-client");
  client.webrtc = gst_element_factory_make("webrtcbin", "client");
  g_object_set(client.webrtc, "bundle-policy", GST_WEBRTC_BUNDLE_POLICY_MAX_BUNDLE, nullptr);
  gst_bin_add(GST_BIN(client.pipeline), client.webrtc);
  g_signal_connect(client.webrtc, "pad-added", G_CALLBACK(on_client_pad_added), &client);
  g_signal_connect(client.webrtc, "on-data-channel", G_CALLBACK(on_client_data_channel), &client);

  auto add_transceiver = [&](const char *caps_str) {
    auto caps = gst_caps_from_string(caps_str);
    GstWebRTCRTPTransceiver *trans = nullptr;
    g_signal_emit_by_name(client.webrtc,
                          "add-transceiver",
                          GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_RECVONLY,
                          caps,
                          &trans);
    gst_caps_unref(caps);
    if (trans) {
      gst_object_unref(trans);
    }
  };
  add_transceiver("application/x-rtp,media=video,encoding-name=H264,clock-rate=90000,payload=98,"
                  "packetization-mode=1,profile-level-id=42e01f");
  add_transceiver("application/x-rtp,media=audio,encoding-name=OPUS,clock-rate=48000,payload=111,encoding-params=2");
  gst_element_set_state(client.pipeline, GST_STATE_PLAYING);

  // Offer (the data channel makes the server's SCTP m-line optional on its side, the browser always opens one)
  GstWebRTCDataChannel *client_channel = nullptr;
  g_signal_emit_by_name(client.webrtc, "create-data-channel", "moonlight.control.test", nullptr, &client_channel);
  REQUIRE(client_channel);

  auto offer_promise = gst_promise_new();
  g_signal_emit_by_name(client.webrtc, "create-offer", nullptr, offer_promise);
  REQUIRE(gst_promise_wait(offer_promise) == GST_PROMISE_RESULT_REPLIED);
  auto offer_sdp = sdp_of_promise_reply(offer_promise, "offer");
  gst_promise_unref(offer_promise);
  {
    GstSDPMessage *msg = nullptr;
    gst_sdp_message_new_from_text(offer_sdp.c_str(), &msg);
    auto desc = gst_webrtc_session_description_new(GST_WEBRTC_SDP_TYPE_OFFER, msg);
    g_signal_emit_by_name(client.webrtc, "set-local-description", desc, nullptr);
    gst_webrtc_session_description_free(desc);
  }

  // The server
  auto event_bus = std::make_shared<events::EventBusType>();
  streaming::webrtc::PeerParams params{};
  params.session.session_id = "9001";
  params.session.event_bus = event_bus;
  params.session.display_mode = {320, 240, 30, false};
  params.producer_id = "webrtc_test";
  params.offer = OfferParams{.app_id = 1, .width = 320, .height = 240, .fps = 30, .bitrate_kbps = 1000};
  params.media = MediaSelection{VideoCodec::H264, 98, 111};
  params.offer_sdp = offer_sdp;
  params.app_name = "Test";
  params.video_pipeline =
      "interpipesrc name=interpipesrc_{session_id}_video listen-to={producer_id}_video is-live=true "
      "stream-sync=restart-ts max-buffers=1 leaky-type=downstream ! videoconvert ! "
      "x264enc tune=zerolatency bitrate={bitrate} key-int-max=30 ! h264parse ! "
      "rtph264pay pt={video_pt} config-interval=-1 aggregate-mode=zero-latency mtu=1200 ! wolf_webrtc.";
  params.audio_pipeline =
      "interpipesrc name=interpipesrc_{session_id}_audio listen-to={producer_id}_audio is-live=true "
      "stream-sync=restart-ts max-buffers=3 leaky-type=downstream ! audioconvert ! audioresample ! "
      "opusenc frame-size=10 ! rtpopuspay pt={audio_pt} ! wolf_webrtc.";

  std::atomic<bool> resumed = false;
  auto resume_handler = event_bus->register_handler<immer::box<events::ResumeStreamEvent>>(
      [&](const immer::box<events::ResumeStreamEvent> &ev) { resumed = ev->session_id == "9001"; });

  auto peer = std::make_shared<streaming::webrtc::Peer>();
  std::promise<std::optional<std::string>> answer;
  auto answer_future = answer.get_future();
  std::thread server([&] {
    streaming::webrtc::start_streaming_webrtc(peer, params, event_bus, [&](auto sdp) {
      answer.set_value(std::move(sdp));
    });
  });

  auto stop_server = [&] {
    event_bus->fire_event(immer::box<events::StopStreamEvent>(events::StopStreamEvent{.session_id = "9001"}));
    server.join();
  };

  REQUIRE(answer_future.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
  auto answer_sdp = answer_future.get();
  REQUIRE(answer_sdp.has_value());
  REQUIRE(answer_sdp->find("a=x-moonlight-app-name:Test") != std::string::npos);

  {
    GstSDPMessage *msg = nullptr;
    REQUIRE(gst_sdp_message_new_from_text(answer_sdp->c_str(), &msg) == GST_SDP_OK);
    auto desc = gst_webrtc_session_description_new(GST_WEBRTC_SDP_TYPE_ANSWER, msg);
    g_signal_emit_by_name(client.webrtc, "set-remote-description", desc, nullptr);
    gst_webrtc_session_description_free(desc);
  }

  // The answer carries every server candidate, so the connection completes without trickling
  CHECK(wait_for([&] { return client.video_packets > 10 && client.audio_packets > 10; }, std::chrono::seconds(15)));
  CHECK(client.video_packets > 10);
  CHECK(client.audio_packets > 10);
  CHECK(wait_for([&] { return client.control_channel.load(); }, std::chrono::seconds(5)));
  CHECK(wait_for([&] { return resumed.load(); }, std::chrono::seconds(5)));

  auto channel_open = wait_for(
      [&] {
        GstWebRTCDataChannelState state;
        g_object_get(client_channel, "ready-state", &state, nullptr);
        return state == GST_WEBRTC_DATA_CHANNEL_STATE_OPEN;
      },
      std::chrono::seconds(5));
  CHECK(channel_open);

  auto last_input = params.session.last_input_at_ns;
  auto before_press = last_input->load();
  if (channel_open) { // sending on a channel that isn't open crashes
    // WebState with 'W' held: type, payload length, sequence number 1, key bitmap
    std::array<std::uint8_t, 38> web_state = {0x01, 0x70, 34, 0, 0, 1};
    web_state[6 + ('W' - 1) / 8] = 1 << (('W' - 1) % 8);
    auto bytes = g_bytes_new(web_state.data(), web_state.size());
    g_signal_emit_by_name(client_channel, "send-data", bytes);
    g_bytes_unref(bytes);
  }
  CHECK(wait_for([&] { return last_input->load() != before_press; }, std::chrono::seconds(5)));
  auto pressed_at = last_input->load();

  stop_server();
  // The key that was still held gets released, which is handled as any other input
  CHECK(last_input->load() > pressed_at);
  g_object_unref(client_channel);
  gst_element_set_state(producers, GST_STATE_NULL);
  gst_object_unref(producers);
}
#endif
