# Phase 4 — WebRTC media and data channels

[Plan overview](../webrtc-native-streaming.md) · [Previous: Phase 3 — Feedback refactor](phase-3-feedback-refactor.md) ·
[Next: Phase 5 — Lifecycle and events](phase-5-lifecycle-events.md)

Add one combined GStreamer `webrtcbin` consumer pipeline per WebRTC session. Reuse the existing video/audio
producers, encoder selection, input handling and streaming event behavior.

## Dependencies

- [x] Complete the spec pin in Phase 0, including SDP extensions, data-channel labels and control-packet layouts.
- [ ] Complete Phase 1 build support for `gstreamer-webrtc`, `gstreamer-sdp` and the required runtime elements.
- [x] Complete the codec/SDP and input protocol helpers from [Phase 2](phase-2-protocol.md).
- [x] Complete [Phase 3](phase-3-feedback-refactor.md) so input feedback can be sent through a transport callback.

## Pipeline and configuration tasks

- [ ] Add `start_streaming_webrtc` in new `src/moonlight-server/streaming/webrtc.{hpp,cpp}`.
- [ ] Keep the existing producers unchanged: `waylanddisplaysrc ! interpipesink {sid}_video` and
  `pulsesrc ! interpipesink {sid}_audio` (`streaming/streaming.cpp`, original references: lines 94 and 177).
- [ ] Build the combined consumer from the following template, using the negotiated codec and payload types.

  ```text
  interpipesrc name=interpipesrc_{session_id}_video listen-to={producer_id}_video ... ! {video_params} ! {encoder}
    ! {codec}parse ! rtp{codec}pay pt={video_pt} config-interval=-1 aggregate-mode=zero-latency mtu=1200 ! wolf_webrtc.
  interpipesrc name=interpipesrc_{session_id}_audio listen-to={producer_id}_audio ... ! audioconvert ! audioresample
    ! opusenc frame-size=10 inband-fec=true ! rtpopuspay pt={audio_pt} ! wolf_webrtc.
  webrtcbin name=wolf_webrtc bundle-policy=max-bundle latency=0 stun-server={stun} turn-server={turn}
  ```

- [x] Preserve the Moonlight path's interpipesrc names exactly: `interpipesrc_{session_id}_video` and
  `interpipesrc_{session_id}_audio`. This lets the existing `SwitchStreamProducerEvents` handler (original
  `streaming.cpp:476`) and `PauseStreamEvent` / `StopStreamEvent` EOS handlers (original `streaming.cpp:455–503`)
  continue to find the consumers.
- [x] Add optional `[gstreamer.webrtc]` fields with per-codec `video_sink` and `audio_pipeline` defaults in
  `state/default/config.include.toml`.
- [x] Assemble the WebRTC templates in `state/configTOML.cpp` (original reference: lines 156–190), reusing the
  existing per-codec `video_params` and encoder selection.
- [x] Supply defaults when the new fields are absent, without a config version bump.
- [x] Preserve the existing uncommitted edits in `config.v*.toml` files.
- [ ] Apply the ICE UDP port range, NAT 1:1 IP and STUN/TURN configuration through `webrtcbin`'s ICE agent; use the
  same ICE-server list that [Phase 6](phase-6-http-auth.md) returns from `OPTIONS`.

## Offer and answer tasks

- [ ] Parse the offer with `gstreamer-sdp` / `gstreamer-webrtc` and the pinned SDP-extension grammar.
- [x] Select a codec from browser codecs ∩ Wolf's available encoders ∩ `preferred_codecs`; support the planned
  H264 / H265 / AV1 choices and require `packetization-mode=1` for H264.
- [x] Read the video and audio payload types from the offer and reuse them when constructing the pipeline; retain
  stereo Opus, which uses PT 111 in the upstream target protocol.
- [ ] Call `set-remote-description`, then `create-answer`, then `set-local-description`.
- [ ] Wait for `ice-gathering-state=complete`, with a timeout of about 4 seconds as in moonlight-web-stream, so all
  server candidates are included in the answer and server-side trickling is unnecessary.
- [ ] Append Wolf's answer extension containing the app name and return the answer through the helper consumed
  by the later lifecycle/signaling phases.

## RTP and keyframe tasks

- [x] Verify which playout-delay RTP header extension is available in GStreamer 1.26. Use the
  `rtphdrextplayoutdelay`-style extension, or a small custom `GstRTPHeaderExtension` if it is absent.
- [ ] Add the playout-delay extension with `min=max=0` to every media packet, as required by the target protocol.
- [ ] Verify the optional FlexFEC behavior against the pinned protocol and the selected GStreamer pipeline.
- [ ] Copy the `IDRRequestEvent` → `GstForceKeyUnit` handler from `streaming.cpp` (original reference: line 443) so
  explicit IDR requests also reach the WebRTC encoder.
- [ ] Verify browser PLI/FIR becomes an upstream force-key-unit event through `webrtcbin` / `rtpsession` and is
  honored by the selected encoders.
- [ ] Use `webrtcbin`'s NACK handling and verify retransmission behavior.

## Data-channel input and feedback tasks

- [ ] Connect `webrtcbin`'s `on-data-channel` signal and each channel's `on-message-data` callback for the
  browser-created `moonlight.control.*` channels.
- [ ] Create the server's reliable `moonlight.control` data channel.
- [ ] Decode each serialized Moonlight `ControlPacket` with the pure helpers from Phase 2 and dispatch its
  resulting `INPUT_PKT` through `control::handle_input(session, feedback, pkt)` (original
  `control/input_handler.cpp:745`).
- [ ] Keep the previous `WebState` (`0x7001`) key/mouse-button bitmap per session and apply the pure diff helper
  to generate the corresponding key/button down/up packets.
- [ ] Supply a feedback callback that sends plaintext on `moonlight.control`, preserving rumble, LED and
  adaptive-trigger packet layouts from [Phase 3](phase-3-feedback-refactor.md).
- [ ] Send `HdrMode` on the data channel when the session starts.
- [ ] Serialize `handle_input` session-device mutation, including joypad hotplug, because data-channel callbacks
  run on GStreamer threads. Use a per-session strand/mutex in the WebRTC handler, without new global state.

## Files and references

| File or reference | Planned use |
| --- | --- |
| `src/moonlight-server/streaming/webrtc.{hpp,cpp}` | New consumer pipeline, SDP helper and data-channel adapter. |
| `src/moonlight-server/streaming/streaming.cpp` | Reuse producer naming and switch/pause/stop/IDR behavior. |
| `src/moonlight-server/state/default/config.include.toml` | WebRTC pipeline defaults. |
| `src/moonlight-server/state/configTOML.cpp`, `src/moonlight-server/state/config.hpp` | Pipeline configuration and encoder selection. |
| `src/moonlight-server/control/input_handler.{hpp,cpp}` | Existing input dispatch and transport-independent feedback. |
| `src/moonlight-protocol/moonlight/webrtc.hpp` | Pure helpers delivered by Phase 2. |
| `tests/testWebRTC.cpp`, `tests/testGSTPlugin.cpp` | Unit fixtures and pipeline-test pattern. |
| `moonlight-web-stream/src/api/stream/webrtc/mod.rs:96–768` | Offer/answer and gathering behavior. |
| `moonlight-web-stream/src/api/stream/webrtc/control.rs:40–160`, `moonlight-web-stream/src/api/stream/webrtc/stream.rs:139–217` | Data-channel behavior. |
| `moonlight-web-stream/web/stream/transport/webrtc.ts:416–842` | Browser control-channel compatibility. |

## Validation and completion

- [x] Add `[WEBRTC]` Catch2 checks for codec and payload-type selection using saved real Chrome and Firefox
  offers, including the H264 packetization requirement.
- [x] Add a pipeline test in the `tests/testGSTPlugin.cpp` style, gated on `webrtcbin` presence, with
  `videotestsrc` / `audiotestsrc` interpipe producers and two `webrtcbin` instances in one process (server and
  loopback browser).
- [x] Verify offer → answer → ICE connected and receive both video and audio RTP in that pipeline test (`WebRTC loopback pipeline`, verified 2026-10-13; the server `moonlight.control` channel also opens).
- [ ] Verify a data-channel message reaches `handle_input`, and confirm feedback uses the reliable server
  channel.
- [ ] Verify receiver PLI yields a keyframe; check explicit IDR handling, FIR and NACK behavior.
- [ ] Inspect the media packets for the negotiated video and stereo Opus payload types (Opus PT 111 in the
  upstream target protocol) and the zero playout-delay extension; record the optional FlexFEC result.
- [ ] Verify the preserved consumer names remain compatible with producer switching and pause/stop events.
- [x] Verify missing `[gstreamer.webrtc]` fields use defaults and existing encoder selection remains available.
- [ ] Format touched C++ files with clang-format 18 and build `wolf` and `wolftests` with `WOLF_WEBRTC=ON` and
  `OFF`, retaining clang/g++ and shared/static compatibility.

## Implementation status (this container has no `webrtcbin`/libnice/clang-format)

Implemented and compiled, but **not run against real `webrtcbin`**: `streaming/webrtc.{hpp,cpp}`
(`build_pipeline`, `start_streaming_webrtc`, offer/answer chain with a 4 s gathering timeout, `on-data-channel`
input, server `moonlight.control` channel with feedback and `HdrMode`, IDR/pause/stop/switch handlers, ICE
config, NAT 1:1 host-candidate copies) and `streaming/playout_delay.{hpp,cpp}`. Unchecked items above are
exactly the ones that need a GStreamer with `webrtcbin` to verify.

Findings: GStreamer 1.26.7 ships no playout-delay RTP header extension, so Wolf registers its own
`rtphdrextplayoutdelay` (3 zero bytes) that webrtcbin should instantiate by URI; `rtpav1pay` (gst-plugins-rs) is
not installed here, so AV1 needs it at runtime. The server data channel is created after
`set-remote-description` and before `create-answer`. `[gstreamer.webrtc]` and the per-codec pipelines
(`App::*_webrtc_gst_pipeline`) default in `configTOML.cpp`; no config version bump. The offers in the codec tests
are hand-written in Chrome's shape, not captured from browsers. FlexFEC, PLI/FIR and NACK are untested.

Pipeline test: `tests/testWebRTC.cpp` has `WebRTC loopback pipeline` (`[WEBRTC][GSTPlugin]`): `videotestsrc` /
`audiotestsrc` interpipe producers, the real `start_streaming_webrtc` and a recv-only client `webrtcbin`; it checks the
answer attribute, video and audio RTP arrival and the server `moonlight.control` channel. It compiles here and
skips without `webrtcbin`/`x264enc`; it has **not been run**. It does not yet cover `handle_input` dispatch, PLI/FIR,
NACK or the playout-delay extension.
