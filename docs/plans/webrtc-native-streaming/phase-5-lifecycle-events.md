# Phase 5 — Session lifecycle and events

[Plan index](../webrtc-native-streaming.md) · [Previous: Phase 4 — Media](phase-4-media.md) · [Next: Phase 6 — HTTP and auth](phase-6-http-auth.md)

## Goal

Connect WebRTC consumers to Wolf's existing session, producer, virtual-display, runner, audio, and lobby lifecycle
through the event bus. WebRTC sessions start without an RTSP handshake, ENet connection, or RTP ping wait.

## Dependencies

- [Phase 4](phase-4-media.md) provides `start_streaming_webrtc`, the offer-to-answer helper, and the existing-name
  interpipe consumers.
- [Phase 0](phase-0-spec-pin.md) defines the pinned offer parameters used by the session event.
- [Phase 6](phase-6-http-auth.md) will supply the authenticated `PairedClient` and invoke this lifecycle from signaling
  endpoints.

## Tasks

- [x] Add a `WebRTCSession` event in `src/moonlight-server/events/events.hpp` carrying `session_id`, `producer_id`,
  `offer_sdp`, video codec and payload type, audio payload type, bitrate, fps, resolution, and an answer promise.
- [x] Reflector: none needed. Like `VideoSession`/`AudioSession`, `WebRTCSession` reflects automatically (non-serializable
  members are `rfl::Skip`); it is part of `EventsVariant` and so is broadcast on the Unix socket.
- [x] Add a transport marker to `StreamSession`, for example `transport = MOONLIGHT | WEBRTC`, and preserve Moonlight as
  the existing path.
- [x] Update the RTSP, ENet, and API paths to ignore WebRTC sessions where their transport-specific behavior applies.
- [x] Reuse `state::create_stream_session(...)` for a new WebRTC stream and the existing resume flow when a session
  already exists, following `rest/endpoints.hpp`.
- [x] Fire `StreamSession` so the existing handler starts producers, the virtual display, runner, and audio sink.
- [x] Add a `WebRTCSession` handler beside the `VideoSession` and `AudioSession` handlers in `sessions/moonlight.cpp`;
  start `start_streaming_webrtc` immediately without a ping wait and deliver its answer through the event's promise.
- [x] Route ICE `disconnected` and `failed` states to `PauseStreamEvent`.
- [x] Route signaling `DELETE` to the same `PauseStreamEvent` path; keep full teardown on `StopStreamEvent`, as for
  Moonlight.
- [x] Reuse the existing pause, stop, and switch-producer handlers through the unchanged
  `interpipesrc_{session_id}_video` and `interpipesrc_{session_id}_audio` names.
- [x] Keep shared session updates consistent with Wolf's immutable snapshots and atom replacement; coordinate components
  through events.

## Completion gate

- [ ] A new WebRTC session starts its existing Wolf resources and consumer without RTSP, ENet, or ping setup.
- [ ] Pausing ends the consumer through the existing EOS handling; resuming uses the existing session flow; stopping
  tears down the session resources.
- [ ] A producer switch reaches the WebRTC video and audio consumers, preserving lobby behavior.
- [ ] Moonlight sessions retain their existing lifecycle, and transport-specific handlers do not act on WebRTC sessions.

## Files and references

Existing files:

- [Events](../../../src/moonlight-server/events/events.hpp) and
  [reflectors](../../../src/moonlight-server/events/reflectors.hpp).
- [Session handlers](../../../src/moonlight-server/sessions/moonlight.cpp): the existing `StreamSession` handler and
  `VideoSession` / `AudioSession` handlers.
- [Session creation](../../../src/moonlight-server/state/sessions.hpp) and [launch/resume
  flow](../../../src/moonlight-server/rest/endpoints.hpp).
- [Streaming handlers](../../../src/moonlight-server/streaming/streaming.cpp): `IDRRequestEvent`, `PauseStreamEvent`,
  `StopStreamEvent`, and `SwitchStreamProducerEvents`.
- `src/moonlight-server/rtsp/`, `src/moonlight-server/control/`, and `src/moonlight-server/api/` for transport
  filtering.

Planned files reused from Phase 4: `src/moonlight-server/streaming/webrtc.{hpp,cpp}`.

## Implementation status (this container has no `webrtcbin`; built with `WOLF_WEBRTC=OFF` only)

Done: `events::WebRTCSession`, `WebRTCIceConfig` (`streaming::webrtc::IceConfig` is an alias),
`SessionTransport` + `StreamSession::transport` (default MOONLIGHT; `create_stream_session` takes it as a last
defaulted argument). RTSP `get_session`, ENet `get_current_session` and the API `StreamSessionStart` skip WebRTC
sessions. The handler in `sessions/moonlight.cpp` validates the session, picks the app's WebRTC pipelines, waits up
to 15 s for a fresh session's Wayland display (producer interpipes exist), then runs `start_streaming_webrtc` and
resolves `answer`. `webrtc.cpp` fires `PauseStreamEvent` on ICE `disconnected`/`failed`.

Implemented in [Phase 6](phase-6-http-auth.md) (`webrtc/endpoints.hpp`, compiled only): firing `StreamSession`, the resume flow and
`DELETE` → `PauseStreamEvent`. The completion
gate needs a GStreamer with `webrtcbin`. Checks run: `wolf`/`wolftests` build clean, `[WEBRTC]` passes; the other
non-GST/Docker tests pass except `testMoonlight.cpp:46` (AV1 pipeline expects `params`, gets `params_zero`; the
zero-copy choice is environment dependent and untouched here, not compared with a baseline) and the hardware-gated
nvidia test. Not formatted with clang-format 18 (not installed).
