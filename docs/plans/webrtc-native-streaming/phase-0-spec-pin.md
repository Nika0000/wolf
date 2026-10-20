# Phase 0 — Pin the client wire specification

[Plan overview](../webrtc-native-streaming.md) · [Next: build support](phase-1-build.md)

Establish the exact browser-facing contract before implementing the protocol. Wolf must remain wire-compatible
with moonlight-web-stream's `web/stream/**` client. All tasks below are pending.

## Dependencies

- No earlier phase is required.
- The source of truth for SDP extensions and serialized control packets is
  [MrCreativ3001/moonlight-common-rust at `bf32348`](https://github.com/MrCreativ3001/moonlight-common-rust/tree/bf32348).
- Use the moonlight-web-stream server and browser client references below to explain how those types are used.

## Tasks

- [x] Fetch the pinned Rust source for `webrtc/offer.rs`, `header.rs`, and the control-packet serializer and
  deserializer; record the revision and source paths so later fixtures can be traced to them.
- [x] Document the WHEP-style signaling contract under `/api/host/stream/webrtc`:
  - [x] `OPTIONS` returns ICE servers as `Link` headers.
  - [x] `POST` accepts `application/sdp`, replies with `201`, answer SDP, and a `Location` header.
  - [x] `PATCH /{id}` accepts `application/trickle-ice-sdpfrag` client candidates.
  - [x] `DELETE /{id}` stops the stream; the server includes all its candidates in the answer instead of trickling.
- [x] Extract the exact SDP extension grammar, including stream parameters (`app_id`, width, height, fps,
  bitrate, hdr, `preferred_codecs`, and the other upstream fields) and the answer extension carrying the app name.
- [x] Record codec and RTP expectations: H264/H265/AV1, browser-offered payload types, H264
  `packetization-mode=1`, Opus PT 111 in stereo, playout-delay min=max=0 on every packet, and optional FlexFEC.
- [x] Record the data-channel labels and reliability settings used by the browser (`moonlight.control.*`) and
  the server (`moonlight.control`, reliable).
- [x] Document the exact serialized Moonlight `ControlPacket` header and payload layouts, including byte order,
  lengths, input packets, feedback packets, and `WebState` (`0x7001`).
- [x] Verify the mapping from upstream control packets to Wolf `INPUT_PKT` and its Sunshine 7.0 layout; document
  any conversion required instead of assuming the bytes can be forwarded unchanged.
- [x] Specify how a previous and next `WebState` key/mouse-button bitmap produce key/button down and up packets.
- [x] Record the server-to-browser feedback contract, including rumble and `HdrMode`, for the later feedback and
  media phases.
- [x] Prepare representative SDP-extension and control-packet byte fixtures from the pinned crate, recording
  their expected decoded values for the phase 2 Catch2 tests.
- [x] Write `docs/modules/dev/pages/webrtc.adoc` with the pinned references, SDP extension grammar, data-channel
  labels, packet layouts, and the mapping to Wolf `INPUT_PKT`. Phase 7 will complete the developer guide.

## Files and references

- Planned documentation: `docs/modules/dev/pages/webrtc.adoc`.
- Planned protocol module: `src/moonlight-protocol/moonlight/webrtc.hpp` (or a dedicated `webrtc_input.hpp` for
  the pure input decoder).
- Planned fixture tests: `tests/testWebRTC.cpp` and fixture assets under `tests/assets/`.
- Upstream signaling: `moonlight-web-stream/src/api/mod.rs:102-108` and
  `src/api/stream/webrtc/mod.rs:96-768`.
- Upstream control and channels: `webrtc/control.rs:40-160`, `webrtc/stream.rs:139-217`, and
  `web/stream/transport/webrtc.ts:416-842`.
- Wolf's existing protocol library: [src/moonlight-protocol](../../../src/moonlight-protocol).

## Validation and completion

- [x] Confirm the documented SDP extensions against both the pinned Rust parser/serializer and the browser
  client's usage.
- [x] Confirm that each selected byte fixture has a source revision and an expected Wolf packet or bitmap diff.
- [x] Resolve the original plan's unknown SDP syntax and `ControlPacket` layout before phase 2 begins.
- [x] Confirm the developer page distinguishes the wire contract from deferred browser UI and cookie work.

[Next: Phase 1 — Build support](phase-1-build.md)
