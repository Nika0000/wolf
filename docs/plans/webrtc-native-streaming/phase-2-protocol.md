# Phase 2 — Implement pure protocol helpers

[Plan overview](../webrtc-native-streaming.md) · [Previous: build support](phase-1-build.md) ·
[Next: feedback refactor](phase-3-feedback-refactor.md)

Implement the SDP-extension and control-packet transformations in `moonlight-protocol`, without server or
GStreamer dependencies.

**Status:** implemented in `src/moonlight-protocol/moonlight/webrtc.{hpp,cpp}` (self-contained: it hardcodes the
INPUT_PKT sizes because `control.hpp` needs `core/`; a test pins them against the structs). Fixtures are inline in
`tests/testWebRTC.cpp`. `[WEBRTC]` passes with WebRTC ON and OFF. Open: clang-format 18 (not installed here).
Decisions: `WebState` first packet is accepted unconditionally; data-channel messages are capped only by the u16
length field; touch/pen/controller layouts are size-checked but not yet fixtured from the crate.

## Dependencies

- [Phase 0](phase-0-spec-pin.md) must resolve the exact extension grammar, packet layouts, and fixture provenance.
- [Phase 1](phase-1-build.md) supplies the build configurations and test harness used to verify integration.

## Tasks

- [x] Add the protocol API in `src/moonlight-protocol/moonlight/webrtc.hpp`; use a separate `webrtc_input.hpp`
  if that is the appropriate home for the input decoder.
- [x] Implement a pure parser and serializer for the pinned SDP extension attributes, including the upstream
  stream parameters and Wolf's answer extension containing the app name.
- [x] Keep full SDP negotiation and GStreamer `set-remote-description`/answer generation in phase 4; expose the
  parsed extension values needed by that phase.
- [x] Implement a pure decoder from serialized moonlight-web-stream `ControlPacket` bytes to Wolf `INPUT_PKT`
  bytes, using the Sunshine 7.0 mapping verified in phase 0.
- [x] Decode `WebState` packet type `0x7001` into the key/mouse-button bitmap.
- [x] Implement `diff(prev_keys, next_keys)` as a pure function returning keyboard and mouse-button down/up
  packets; keep the previous state in the caller rather than global mutable state.
- [x] Define malformed or unsupported packet handling according to the pinned wire contract so later
  data-channel callbacks can reject invalid input safely.
- [x] Add `tests/testWebRTC.cpp` to the Catch2 test target with the `[WEBRTC]` tag.
- [x] Add the phase 0 byte fixtures and expected outputs to the tests (inline), preserving their pinned source
  revision.

## Files and references

- Planned API: `src/moonlight-protocol/moonlight/webrtc.hpp` and, if split out,
  `src/moonlight-protocol/moonlight/webrtc_input.hpp`.
- Planned tests and fixtures: `tests/testWebRTC.cpp`, `tests/assets/`.
- Existing targets: [src/moonlight-protocol/CMakeLists.txt](../../../src/moonlight-protocol/CMakeLists.txt) and
  [tests/CMakeLists.txt](../../../tests/CMakeLists.txt).
- Existing packet/input tests: [tests/testMoonlight.cpp](../../../tests/testMoonlight.cpp) and
  [tests/testControl.cpp](../../../tests/testControl.cpp).
- Pinned wire documentation produced by phase 0: `docs/modules/dev/pages/webrtc.adoc`.
- Later dispatch target: `control::handle_input` in `src/moonlight-server/control/input_handler.cpp`, originally
  referenced at line 745. This phase produces its input bytes; the later media/input wiring calls it.

## Validation and completion

- [x] Test SDP extension parse/serialize round trips using the pinned syntax and expected parameter values.
- [x] Test `ControlPacket` → `INPUT_PKT` conversions against byte fixtures from the Rust crate.
- [x] Test `WebState` decoding and diffs for unchanged state, key/button presses, and key/button releases.
- [x] Test malformed/truncated packets against the decoder's documented error behavior.
- [x] Confirm these helpers compile without introducing server runtime or GStreamer dependencies into
  `moonlight-protocol`.
- [x] Run the new `[WEBRTC]` Catch2 tests and the relevant existing protocol tests.
- [x] Build `wolf` and `wolftests` with `WOLF_WEBRTC=ON` and `OFF`.
- [ ] Apply clang-format 18 to touched C++ files.

Codec/payload-type selection tests using real Chrome and Firefox offers are completed with the GStreamer offer
handling in [phase 4](phase-4-media.md).

[Next: Phase 3 — Feedback refactor](phase-3-feedback-refactor.md)
