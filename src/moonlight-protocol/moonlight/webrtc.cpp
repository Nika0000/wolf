#include <algorithm>
#include <boost/endian/conversion.hpp>
#include <cctype>
#include <charconv>
#include <cstring>
#include <moonlight/webrtc.hpp>
#include <string>
#include <vector>

namespace moonlight::webrtc {

static constexpr std::string_view ATTR_PREFIX = "a=x-moonlight-";

/**
 * Takes the first line off `text`, without its terminator
 */
static std::string_view next_line(std::string_view &text) {
  auto eol = text.find('\n');
  auto line = text.substr(0, eol);
  text = eol == std::string_view::npos ? std::string_view{} : text.substr(eol + 1);
  if (!line.empty() && line.back() == '\r') {
    line.remove_suffix(1);
  }
  return line;
}

/**
 * Strict decimal u32: no sign, no whitespace, no trailing characters
 */
static std::optional<std::uint32_t> parse_u32(std::string_view text) {
  std::uint32_t value = 0;
  auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc() || end != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

/**
 * Exactly "0" or "1"
 */
static std::optional<bool> parse_bool(std::string_view text) {
  if (text == "0" || text == "1") {
    return text == "1";
  }
  return std::nullopt;
}

static bool parse_mode(std::string_view text, OfferParams &params) {
  auto first = text.find('x');
  auto second = first == std::string_view::npos ? first : text.find('x', first + 1);
  if (second == std::string_view::npos) {
    return false;
  }
  auto width = parse_u32(text.substr(0, first));
  auto height = parse_u32(text.substr(first + 1, second - first - 1));
  auto fps = parse_u32(text.substr(second + 1));
  if (!width || !height || !fps) {
    return false;
  }
  params.width = *width;
  params.height = *height;
  params.fps = *fps;
  return true;
}

std::optional<OfferParams> parse_offer(std::string_view sdp) {
  OfferParams params{};
  bool has_app_id = false, has_mode = false, has_bitrate = false;

  while (!sdp.empty()) {
    auto line = next_line(sdp);
    if (!line.starts_with(ATTR_PREFIX)) {
      continue;
    }

    line.remove_prefix(ATTR_PREFIX.size());
    auto colon = line.find(':');
    if (colon == std::string_view::npos) {
      continue;
    }
    auto name = line.substr(0, colon);
    auto value = line.substr(colon + 1);

    if (name == "app-id") {
      auto parsed = parse_u32(value);
      if (!parsed)
        return std::nullopt;
      params.app_id = *parsed;
      has_app_id = true;
    } else if (name == "mode") {
      if (!parse_mode(value, params))
        return std::nullopt;
      has_mode = true;
    } else if (name == "bitrate") {
      auto parsed = parse_u32(value);
      if (!parsed)
        return std::nullopt;
      params.bitrate_kbps = *parsed;
      has_bitrate = true;
    } else if (name == "hdr") {
      auto parsed = parse_bool(value);
      if (!parsed)
        return std::nullopt;
      params.hdr = *parsed;
    } else if (name == "local-audio-play-mode") {
      auto parsed = parse_bool(value);
      if (!parsed)
        return std::nullopt;
      params.local_audio_play_mode = *parsed;
    } else if (name == "preferred-codec" || name == "preferred-audio" || name == "host-id") {
      auto parsed = parse_u32(value);
      if (!parsed)
        return std::nullopt;
      (name == "preferred-codec"   ? params.preferred_codec
       : name == "preferred-audio" ? params.preferred_audio
                                   : params.host_id) = *parsed;
    }
  }

  if (!has_app_id || !has_mode || !has_bitrate) {
    return std::nullopt;
  }
  return params;
}

std::string serialize_offer_attributes(const OfferParams &params) {
  auto attr = [](std::string_view name, const std::string &value) {
    return std::string(ATTR_PREFIX) + std::string(name) + ":" + value + "\r\n";
  };
  auto out =
      attr("app-id", std::to_string(params.app_id)) +
      attr("mode",
           std::to_string(params.width) + "x" + std::to_string(params.height) + "x" + std::to_string(params.fps)) +
      attr("bitrate", std::to_string(params.bitrate_kbps)) + attr("hdr", params.hdr ? "1" : "0") +
      attr("local-audio-play-mode", params.local_audio_play_mode ? "1" : "0");
  if (params.preferred_codec)
    out += attr("preferred-codec", std::to_string(*params.preferred_codec));
  if (params.preferred_audio)
    out += attr("preferred-audio", std::to_string(*params.preferred_audio));
  if (params.host_id)
    out += attr("host-id", std::to_string(*params.host_id));
  return out;
}

std::string serialize_answer_attributes(std::string_view app_name) {
  if (app_name.empty()) {
    return {};
  }
  // The value runs to the end of the line, so line breaks must not be smuggled in
  std::string name(app_name);
  std::replace_if(name.begin(), name.end(), [](char c) { return c == '\r' || c == '\n'; }, ' ');
  return std::string(ATTR_PREFIX) + "app-name:" + name + "\r\n";
}

static constexpr std::size_t HEADER_SIZE = 4;

static std::uint16_t read_le16(const std::uint8_t *p) {
  return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

// Wire constants of the INPUT_PKT family, see moonlight/control.hpp (pinned against it in tests/testWebRTC.cpp)
static constexpr std::uint16_t INPUT_DATA = 0x0206;
static constexpr std::uint16_t IDR_FRAME = 0x0302;
static constexpr std::size_t INPUT_HEADER_SIZE = 12; // type, length, data_size, input type
static constexpr std::size_t MOUSE_BUTTON_SIZE = 13;
static constexpr std::size_t KEYBOARD_SIZE = 18;

enum INPUT_TYPE : std::uint32_t {
  MOUSE_MOVE_REL = 0x00000007,
  MOUSE_MOVE_ABS = 0x00000005,
  MOUSE_BUTTON_PRESS = 0x00000008,
  MOUSE_BUTTON_RELEASE = 0x00000009,
  KEY_PRESS = 0x00000003,
  KEY_RELEASE = 0x00000004,
  MOUSE_SCROLL = 0x0000000A,
  MOUSE_HSCROLL = 0x55000001,
  TOUCH = 0x55000002,
  PEN = 0x55000003,
  CONTROLLER_MULTI = 0x0000000C,
  CONTROLLER_ARRIVAL = 0x55000004,
  CONTROLLER_TOUCH = 0x55000005,
  CONTROLLER_MOTION = 0x55000006,
  CONTROLLER_BATTERY = 0x55000007,
  HAPTICS = 0x0000000D,
  UTF8_TEXT = 0x00000017,
};

enum KEYBOARD_MODIFIERS : std::uint8_t {
  MOD_NONE = 0x00,
  MOD_SHIFT = 0x01,
  MOD_CTRL = 0x02,
  MOD_ALT = 0x04,
  MOD_META = 0x08
};

/**
 * Smallest valid size of a whole INPUT_PKT for the given input type, 0 when the type is not accepted
 */
static std::size_t min_input_size(std::uint32_t type) {
  switch (type) {
  case MOUSE_MOVE_REL:
    return 16;
  case MOUSE_MOVE_ABS:
    return 22;
  case MOUSE_BUTTON_PRESS:
  case MOUSE_BUTTON_RELEASE:
    return MOUSE_BUTTON_SIZE;
  case KEY_PRESS:
  case KEY_RELEASE:
    return KEYBOARD_SIZE;
  case MOUSE_SCROLL:
    return 18;
  case MOUSE_HSCROLL:
    return 14;
  case TOUCH:
    return 40;
  case PEN:
    return 40;
  case CONTROLLER_MULTI:
    return 38;
  case CONTROLLER_ARRIVAL:
    return 19;
  case CONTROLLER_TOUCH:
    return 32;
  case CONTROLLER_MOTION:
    return 28;
  case CONTROLLER_BATTERY:
    return 16;
  case HAPTICS:
    return 14;
  case UTF8_TEXT:
    return INPUT_HEADER_SIZE + 1; // variable length, at least one byte of text
  }
  return 0;
}

static Decoded decode_input(std::span<const std::uint8_t> message) {
  if (message.size() < INPUT_HEADER_SIZE) {
    return DecodeError::TRUNCATED;
  }

  std::uint32_t data_size, type;
  std::memcpy(&data_size, message.data() + HEADER_SIZE, sizeof(data_size));
  std::memcpy(&type, message.data() + HEADER_SIZE + sizeof(data_size), sizeof(type));
  // data_size counts the input type and body, i.e. everything after the data_size field itself
  if (boost::endian::big_to_native(data_size) != message.size() - HEADER_SIZE - sizeof(data_size)) {
    return DecodeError::LENGTH_MISMATCH;
  }

  auto min_size = min_input_size(boost::endian::little_to_native(type));
  if (min_size == 0) {
    return DecodeError::UNSUPPORTED;
  }
  if (message.size() < min_size) {
    return DecodeError::TRUNCATED;
  }
  return InputPacket{std::vector<std::uint8_t>(message.begin(), message.end())};
}

Decoded decode_message(std::span<const std::uint8_t> message) {
  if (message.size() < HEADER_SIZE) {
    return DecodeError::TRUNCATED;
  }
  auto type = read_le16(message.data());
  auto length = read_le16(message.data() + 2);

  if (type == WEB_STATE_TYPE) {
    // Trailing bytes are tolerated for WebState, but the declared payload must be complete
    if (message.size() < WEB_STATE_SIZE || length < WEB_STATE_SIZE - HEADER_SIZE) {
      return DecodeError::TRUNCATED;
    }
    WebState state{};
    state.sequence_number = static_cast<std::uint16_t>((message[4] << 8) | message[5]);
    std::copy_n(message.begin() + 6, state.keys.size(), state.keys.begin());
    return state;
  }

  if (message.size() - HEADER_SIZE != length) {
    return DecodeError::LENGTH_MISMATCH;
  }

  switch (type) {
  case INPUT_DATA:
    return decode_input(message);
  case IDR_FRAME:
    return IdrRequest{};
  default:
    return DecodeError::UNSUPPORTED;
  }
}

bool is_newer_sequence(std::optional<std::uint16_t> last, std::uint16_t sequence) {
  if (!last) {
    return true;
  }
  auto distance = sequence > *last ? sequence - *last : *last - sequence;
  return !(sequence <= *last && distance < 1000);
}

enum VK : int {
  VK_LBUTTON = 0x01,
  VK_RBUTTON = 0x02,
  VK_MBUTTON = 0x04,
  VK_XBUTTON1 = 0x05,
  VK_XBUTTON2 = 0x06,
};

static bool is_set(const KeyBitmap &keys, int vk) {
  auto bit = vk - 1;
  return (keys[bit / 8] >> (bit % 8)) & 1;
}

static bool any_set(const KeyBitmap &keys, std::initializer_list<int> vks) {
  return std::any_of(vks.begin(), vks.end(), [&](int vk) { return is_set(keys, vk); });
}

static std::uint8_t modifiers_of(const KeyBitmap &keys) {
  std::uint8_t modifiers = MOD_NONE;
  if (any_set(keys, {0x10, 0xA0, 0xA1}))
    modifiers |= MOD_SHIFT;
  if (any_set(keys, {0x11, 0xA2, 0xA3}))
    modifiers |= MOD_CTRL;
  if (any_set(keys, {0x12, 0xA4, 0xA5}))
    modifiers |= MOD_ALT;
  if (any_set(keys, {0x5B, 0x5C}))
    modifiers |= MOD_META;
  return modifiers;
}

/**
 * @return the Moonlight button id (1 left, 2 middle, 3 right, 4 X1, 5 X2) or 0 if `vk` is not a mouse button
 */
static std::uint8_t mouse_button_of(int vk) {
  switch (vk) {
  case VK_LBUTTON:
    return 1;
  case VK_MBUTTON:
    return 2;
  case VK_RBUTTON:
    return 3;
  case VK_XBUTTON1:
    return 4;
  case VK_XBUTTON2:
    return 5;
  default:
    return 0;
  }
}

static void put_le16(std::vector<std::uint8_t> &out, std::uint16_t value) {
  out.push_back(value & 0xFF);
  out.push_back(value >> 8);
}

static void put_le32(std::vector<std::uint8_t> &out, std::uint32_t value) {
  put_le16(out, value & 0xFFFF);
  put_le16(out, value >> 16);
}

/**
 * Builds an INPUT_PKT: LE type and length, BE data_size, LE input type, then the zero padded `body`
 */
static InputPacket
make_input_packet(std::uint32_t input_type, std::size_t total_size, const std::vector<std::uint8_t> &body) {
  std::vector<std::uint8_t> out;
  out.reserve(total_size);
  put_le16(out, INPUT_DATA);
  put_le16(out, static_cast<std::uint16_t>(total_size - HEADER_SIZE));
  auto data_size = static_cast<std::uint32_t>(total_size - HEADER_SIZE - sizeof(std::uint32_t));
  for (int shift = 24; shift >= 0; shift -= 8) {
    out.push_back((data_size >> shift) & 0xFF);
  }
  put_le32(out, input_type);
  out.insert(out.end(), body.begin(), body.end());
  out.resize(total_size, 0);
  return {std::move(out)};
}

static InputPacket make_input(int vk, bool down, std::uint8_t modifiers) {
  if (auto button = mouse_button_of(vk)) {
    return make_input_packet(down ? MOUSE_BUTTON_PRESS : MOUSE_BUTTON_RELEASE, MOUSE_BUTTON_SIZE, {button});
  }
  // flags (always 0), key code (LE), modifiers, 2 bytes zero padding
  return make_input_packet(down ? KEY_PRESS : KEY_RELEASE,
                           KEYBOARD_SIZE,
                           {0, static_cast<std::uint8_t>(vk & 0xFF), static_cast<std::uint8_t>(vk >> 8), modifiers});
}

std::vector<InputPacket> diff(const KeyBitmap &prev, const KeyBitmap &next) {
  std::vector<InputPacket> out;
  auto modifiers = modifiers_of(next);

  for (bool down : {true, false}) {
    for (int vk = 1; vk <= 256; vk++) {
      if (down ? (is_set(next, vk) && !is_set(prev, vk)) : (is_set(prev, vk) && !is_set(next, vk))) {
        out.push_back(make_input(vk, down, modifiers));
      }
    }
  }
  return out;
}

struct RtpMap {
  std::string media;
  std::uint8_t pt;
  std::string name; // upper-cased encoding name
  std::string clock_and_channels;
  std::string fmtp;
};

static std::vector<RtpMap> parse_rtpmaps(std::string_view sdp) {
  std::vector<RtpMap> maps;
  std::string media;
  while (!sdp.empty()) {
    auto line = next_line(sdp);
    if (line.starts_with("m=")) {
      media = std::string(line.substr(2, line.find(' ') - 2));
    } else if (line.starts_with("a=rtpmap:")) {
      line.remove_prefix(9);
      auto space = line.find(' ');
      auto slash = space == std::string_view::npos ? space : line.find('/', space);
      auto pt = parse_u32(line.substr(0, space));
      if (space == std::string_view::npos || slash == std::string_view::npos || !pt || *pt > 127) {
        continue;
      }
      std::string name(line.substr(space + 1, slash - space - 1));
      std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::toupper(c); });
      maps.push_back({media, static_cast<std::uint8_t>(*pt), name, std::string(line.substr(slash + 1)), ""});
    } else if (line.starts_with("a=fmtp:")) {
      line.remove_prefix(7);
      auto space = line.find(' ');
      auto pt = parse_u32(line.substr(0, space));
      if (space == std::string_view::npos || !pt) {
        continue;
      }
      for (auto &map : maps) {
        if (map.pt == *pt && map.media == media) {
          map.fmtp = std::string(line.substr(space + 1));
        }
      }
    }
  }
  return maps;
}

static bool has_fmtp_param(std::string fmtp, const std::string &param) {
  fmtp.erase(std::remove(fmtp.begin(), fmtp.end(), ' '), fmtp.end());
  return (";" + fmtp + ";").find(";" + param + ";") != std::string::npos;
}

std::optional<MediaSelection> select_media(std::string_view offer_sdp,
                                           std::optional<std::uint32_t> preferred_codec,
                                           const CodecAvailability &available) {
  auto maps = parse_rtpmaps(offer_sdp);

  struct Candidate {
    VideoCodec codec;
    const char *name;
    bool available;
    std::uint32_t mask;
    bool hdr;
  };
  // Main10 goes first, AV1 is only encoded in 8-bit
  const Candidate candidates[] = {{VideoCodec::H265, "H265", available.h265_main10, 0x0100 | 0x0200, true},
                                  {VideoCodec::AV1, "AV1", available.av1, 0x10000 | 0x20000, false},
                                  {VideoCodec::H265, "H265", available.h265, 0x0100 | 0x0200, false},
                                  {VideoCodec::H264, "H264", available.h264, 0x0001, false}};

  auto find_pt = [&](const Candidate &c) -> std::optional<std::uint8_t> {
    if (!c.available) {
      return std::nullopt;
    }
    for (const auto &map : maps) {
      if (map.media != "video" || map.name != c.name) {
        continue;
      }
      if (c.codec == VideoCodec::H264 && !has_fmtp_param(map.fmtp, "packetization-mode=1")) {
        continue;
      }
      if (c.codec == VideoCodec::H265) {
        // RFC 7798: without a profile-id the payload is Main
        bool is_main = map.fmtp.find("profile-id=") == std::string::npos || has_fmtp_param(map.fmtp, "profile-id=1");
        if (c.hdr ? !has_fmtp_param(map.fmtp, "profile-id=2") : !is_main) {
          continue;
        }
      }
      return map.pt;
    }
    return std::nullopt;
  };

  std::optional<MediaSelection> result;
  for (bool only_preferred : {true, false}) {
    if (only_preferred && !preferred_codec) {
      continue;
    }
    for (const auto &c : candidates) {
      if (only_preferred && !(*preferred_codec & c.mask)) {
        continue;
      }
      if (auto pt = find_pt(c)) {
        result = MediaSelection{c.codec, *pt, 0, c.hdr};
        break;
      }
    }
    if (result) {
      break;
    }
  }
  if (!result) {
    return std::nullopt;
  }

  for (const auto &map : maps) {
    if (map.media == "audio" && map.name == "OPUS" && map.clock_and_channels == "48000/2") {
      result->audio_pt = map.pt;
      return result;
    }
  }
  return std::nullopt;
}

std::vector<TrickleCandidate> parse_trickle_candidates(std::string_view sdpfrag) {
  std::vector<TrickleCandidate> candidates;
  std::optional<std::uint32_t> mline;
  while (!sdpfrag.empty()) {
    auto line = next_line(sdpfrag);
    if (line.starts_with("m=")) {
      mline = mline ? *mline + 1 : 0;
    } else if (line.starts_with("a=candidate:")) {
      candidates.push_back({mline.value_or(0), std::string(line.substr(2))});
    }
  }
  return candidates;
}

} // namespace moonlight::webrtc
