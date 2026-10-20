# Native WebRTC streaming in Wolf

## Context and decisions

Browsers cannot speak the Moonlight protocol (RTSP, ENet, custom RTP/FEC, and mTLS pairing). Today they
need the `moonlight-web-stream` bridge. That bridge reassembles Sunshine's encoded frames and
re-packetizes them into WebRTC RTP with webrtc-rs without re-encoding. Wolf owns the encoder, so it can
feed encoded frames directly into WebRTC without the bridge or a second hop.

- Stack: **GStreamer `webrtcbin`**.
- Scope: **server side**, wire-compatible with moonlight-web-stream's streaming client (`web/stream/**`).
- Browser auth: **PIN pairing that issues a bearer token**.
- Reuse Wolf's producers, virtual displays, runners, paired-client settings, input handling, and event bus.
- Keep protocol helpers pure and free of server dependencies. Use immutable state snapshots and
  per-session coordination for callbacks; add no global mutable state.
- Preserve the existing uncommitted edits, including `state/default/config.v*.toml`.

## Phase tracker

Phases 0, 2 and 6 are implemented as far as this container allows (phases 1, 3, 4, 5 and 6 keep gates that need `webrtcbin` or clang-format 18); phase 7 documentation is done, its verification gates are pending. Check a task in its phase file when it is implemented and verified. Check a phase
below only when its tasks and completion checks are complete. Dependencies describe required inputs;
follow the numbered order for integration.

- [x] [Phase 0 — Pin the wire specification](webrtc-native-streaming/phase-0-spec-pin.md): capture the
  SDP extensions and control-packet layouts from the pinned Rust crate.
- [ ] [Phase 1 — Build and runtime support](webrtc-native-streaming/phase-1-build.md): add dependencies,
  the `WOLF_WEBRTC` option, stubs, and runtime capability checks.
- [ ] [Phase 2 — Pure protocol helpers](webrtc-native-streaming/phase-2-protocol.md): implement SDP
  extension parsing, control-packet decoding, WebState diffing, and fixture tests.
- [ ] [Phase 3 — Feedback refactor](webrtc-native-streaming/phase-3-feedback-refactor.md): decouple
  input feedback from ENet while preserving Moonlight behavior.
- [ ] [Phase 4 — WebRTC media](webrtc-native-streaming/phase-4-media.md): add the consumer pipeline,
  codec negotiation, SDP answer generation, data channels, and media configuration.
- [ ] [Phase 5 — Lifecycle and events](webrtc-native-streaming/phase-5-lifecycle-events.md): integrate
  WebRTC sessions with producers, lobbies, transport selection, and pause/stop behavior.
- [ ] [Phase 6 — HTTP signaling and auth](webrtc-native-streaming/phase-6-http-auth.md): add the browser
  server, PIN pairing, bearer-token persistence, signaling endpoints, CORS, and network settings.
- [ ] [Phase 7 — Documentation and final validation](webrtc-native-streaming/phase-7-docs-validation.md):
  document deployment and development, then validate browser streaming and Moonlight coexistence.

| Phase | Required inputs |
| --- | --- |
| 0 | None |
| 1 | Shared stack decision; phase 0 findings inform dependency checks |
| 2 | Phase 0; phase 1 for integration builds and tests |
| 3 | Existing input and ENet behavior; independent of WebRTC media |
| 4 | Phases 0–3 |
| 5 | Phases 0 and 4; phase 6 adds the HTTP entry points |
| 6 | Phases 0–5 |
| 7 | Phases 0–6 |

## Shared wire protocol target

The target copies moonlight-web-stream's streaming transport. Phase 0 must pin the exact syntax and
binary layout before implementation; the references below are starting points from the original plan.

### Signaling

WHEP-style HTTP lives under `/api/host/stream/webrtc`:

- `OPTIONS` returns ICE servers as `Link` headers.
- `POST` with `application/sdp` carries the offer. Stream parameters (`app_id`, width, height, fps,
  bitrate, hdr, `preferred_codecs`, and others) use SDP extension attributes. Wolf replies `201` with
  the answer SDP and a `Location` header.
- `PATCH /{id}` with `application/trickle-ice-sdpfrag` carries client candidates.
- `DELETE /{id}` stops the stream; the lifecycle path uses `PauseStreamEvent` for disconnect/delete.
- The server does not trickle: all server candidates are included in the answer.
- Signaling uses `Authorization: Bearer <token>`. Cookie compatibility is deferred to client work.
- Map moonlight-web-stream's `host_id` to a fixed Wolf host and `app_id` to Wolf's app id.

References: `moonlight-web-stream/src/api/mod.rs:102-108` and
`moonlight-web-stream/src/api/stream/webrtc/mod.rs:96-768`.

### Media and control

- Video: H264, H265, or AV1, reusing the browser's offered payload types. H264 requires
  `packetization-mode=1`.
- Every RTP packet carries a playout-delay extension with min=max=0.
- Audio: stereo Opus, PT 111 in the upstream target; phase 4 reads the offer's audio payload type.
- Optional FlexFEC.
- The browser opens `moonlight.control.*` data channels. The server opens reliable `moonlight.control`
  for feedback, including rumble and HdrMode.
- Channel payloads are serialized Moonlight `ControlPacket` values. Custom `WebState` (`0x7001`)
  carries key and mouse-button bitmaps; diff consecutive states into down/up input events.

References: `moonlight-web-stream/src/api/stream/webrtc/control.rs:40-160`,
`moonlight-web-stream/src/api/stream/webrtc/stream.rs:139-217`, and
`moonlight-web-stream/web/stream/transport/webrtc.ts:416-842`.
The exact SDP extensions and `ControlPacket` layout live in
`MrCreativ3001/moonlight-common-rust@bf32348` (`webrtc/offer.rs`, `header.rs`, and the packet serializer).

## Verification approach

Each phase contains its own validation checklist. Protocol fixtures and new unit tests use the
`[WEBRTC]` Catch2 tag. Media validation uses two local `webrtcbin` instances with interpipe test
producers. Final validation covers Chrome and Firefox, input and feedback, lobby switching,
pause/resume, concurrent Moonlight sessions, and enabled/disabled builds across the supported matrix.

## Known limitations and follow-ups

- No adaptive bitrate. REMB/TWCC to encoder bitrate needs a new event later.
- The HDR/colorspace extension is not sent, matching upstream.
- Audio is stereo only, matching upstream.
- WebSocket/WebCodecs fallback transport is out of scope.
- Browser UI and launcher API are deferred to a separate plan.
