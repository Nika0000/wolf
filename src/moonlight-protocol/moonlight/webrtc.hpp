#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

/**
 * Pure helpers for the browser (WebRTC) transport, wire-compatible with moonlight-web-stream.
 * See docs/modules/dev/pages/webrtc.adoc for the pinned wire contract.
 */
namespace moonlight::webrtc {

/**
 * Stream parameters carried by the session-level `a=x-moonlight-*` attributes of a client SDP offer
 */
struct OfferParams {
  std::uint32_t app_id;
  std::uint32_t width;
  std::uint32_t height;
  std::uint32_t fps;
  std::uint32_t bitrate_kbps;
  bool hdr = false;
  bool local_audio_play_mode = true;
  std::optional<std::uint32_t> preferred_codec = std::nullopt; // bitmask of VIDEO_FORMAT_*
  std::optional<std::uint32_t> preferred_audio = std::nullopt;
  std::optional<std::uint32_t> host_id = std::nullopt;

  bool operator==(const OfferParams &) const = default;
};

/**
 * Extracts the stream parameters from an SDP offer. Unknown attributes are ignored.
 *
 * @return std::nullopt when a required attribute is missing or any known attribute is malformed
 */
std::optional<OfferParams> parse_offer(std::string_view sdp);

/**
 * Serializes the attributes of `params`, one `a=...\r\n` line each, ready to be appended to an SDP
 */
std::string serialize_offer_attributes(const OfferParams &params);

/**
 * Serializes the answer attributes (`x-moonlight-app-name`) to be appended to the answer SDP.
 * Wolf never advertises microphone support.
 */
std::string serialize_answer_attributes(std::string_view app_name);

/**
 * Key and mouse-button state of a `WebState` packet: bit (vk - 1) for vk in 1..=256, LSB first
 */
using KeyBitmap = std::array<std::uint8_t, 32>;

constexpr std::uint16_t WEB_STATE_TYPE = 0x7001;
constexpr std::size_t WEB_STATE_SIZE = 38;

struct WebState {
  std::uint16_t sequence_number;
  KeyBitmap keys;

  bool operator==(const WebState &) const = default;
};

/**
 * A validated, serialized INPUT_PKT (including its 4 bytes header), ready for the input handler
 */
struct InputPacket {
  std::vector<std::uint8_t> bytes;

  bool operator==(const InputPacket &) const = default;
};

/**
 * The client asked for a new IDR frame
 */
struct IdrRequest {
  bool operator==(const IdrRequest &) const = default;
};

enum class DecodeError {
  TRUNCATED,       ///< shorter than its header or than the minimum for its type
  LENGTH_MISMATCH, ///< the length fields disagree with the size of the message
  UNSUPPORTED      ///< a packet type (or input type) that is not accepted from browsers
};

using Decoded = std::variant<InputPacket, WebState, IdrRequest, DecodeError>;

/**
 * Decodes one data-channel message (one `ControlPacket`: u16 LE type, u16 LE length, payload).
 * Never reads past `message`; malformed input yields a DecodeError instead of a packet.
 */
Decoded decode_message(std::span<const std::uint8_t> message);

/**
 * Whether a WebState with `sequence` should be applied, given the sequence of the last applied one.
 * Stale and duplicate packets (not newer and within 1000 of the last) are dropped; larger jumps are accepted,
 * which covers wraparound. The first packet is always accepted.
 */
bool is_newer_sequence(std::optional<std::uint16_t> last, std::uint16_t sequence);

/**
 * Expands the difference between two key states into INPUT_PKT keyboard and mouse-button packets:
 * first all presses and then all releases, each in ascending VK order. Modifiers are taken from `next`.
 */
std::vector<InputPacket> diff(const KeyBitmap &prev, const KeyBitmap &next);

/**
 * An ICE candidate from a `application/trickle-ice-sdpfrag` body
 */
struct TrickleCandidate {
  std::uint32_t mline_index;
  std::string candidate; // "candidate:..." without the `a=` prefix

  bool operator==(const TrickleCandidate &) const = default;
};

/**
 * Extracts the `a=candidate:` lines of an SDP fragment; the m-line index is the (zero based) number of the
 * preceding `m=` line, or 0 when the fragment has none. `a=end-of-candidates` and everything else is ignored.
 */
std::vector<TrickleCandidate> parse_trickle_candidates(std::string_view sdpfrag);

enum class VideoCodec {
  H264,
  H265,
  AV1
};

/**
 * Which video codecs Wolf can encode on this host
 */
struct CodecAvailability {
  bool h264 = true;
  bool h265 = false;
  bool av1 = false;
  bool h265_main10 = false;
  bool av1_10bit = false;
};

/**
 * The codec and the payload types picked from a browser offer; the answer and the RTP payloaders reuse them
 */
struct MediaSelection {
  VideoCodec video;
  std::uint8_t video_pt;
  std::uint8_t audio_pt;
  bool hdr = false; ///< 10-bit

  bool operator==(const MediaSelection &) const = default;
};

/**
 * Picks the video codec (browser codecs ∩ `available` ∩ `preferred_codec`, falling back to the offered codecs
 * when no preferred one matches; order AV1, H265, H264) and the stereo Opus payload type from an SDP offer.
 * H264 is only accepted with `packetization-mode=1`. With `available.h265_main10` an H265 `profile-id=2` payload is
 * picked first, it is never picked otherwise. AV1 has one payload for 8 and 10 bit, `available.av1_10bit` makes
 * its selection HDR.
 *
 * @return std::nullopt when no usable video codec or no Opus audio is offered
 */
std::optional<MediaSelection> select_media(std::string_view offer_sdp,
                                           std::optional<std::uint32_t> preferred_codec,
                                           const CodecAvailability &available);

} // namespace moonlight::webrtc
