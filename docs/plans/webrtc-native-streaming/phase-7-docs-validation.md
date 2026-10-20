# Phase 7 — Documentation and release validation

[Plan index](../webrtc-native-streaming.md) · [Previous: Phase 6 — HTTP and auth](phase-6-http-auth.md)

## Goal

Document native WebRTC deployment and its pinned developer contract, then verify the complete server path and
coexistence with Moonlight. All checklist items remain pending until the implementation and its verification are
complete.

**Status:** documentation tasks done (`docs/modules/user/pages/webrtc.adoc`, completed dev page, nav). `[WEBRTC]` (12 cases) and
`[CONTROL]` pass in `build/`. `LocalState load TOML` in `testMoonlight.cpp` fails here only on host-GPU gates (zero-copy
AV1 params, render node `renderD129` vs `renderD128`). Pipeline test, browser end-to-end checks, clang/static matrix and
clang-format 18 remain blocked: this container has no `webrtcbin`, browsers or clang-format.

## Dependencies

- [Phases 0–6](../webrtc-native-streaming.md) provide the pinned specification, build integration, protocol helpers,
  feedback callbacks, media pipeline, session lifecycle, and authenticated signaling server.
- [Phase 0](phase-0-spec-pin.md) creates the developer specification page; this phase completes it with the implemented
  behavior and deployment details.

## Tasks

### Documentation

- [x] Add a user page at `docs/modules/user/pages/webrtc.adoc` covering feature availability and the
  `[gstreamer.webrtc]` configuration, signaling port, allowed CORS origins, and PIN pairing / bearer-token flow.
- [x] Document HTTPS with Wolf's certificate and the optional HTTP mode behind a reverse proxy, including the browser
  secure-context requirement for gamepad and keyboard lock.
- [x] Document ICE UDP ports, NAT 1:1 IP configuration, STUN/TURN setup, and the ICE-server list returned by `OPTIONS`.
- [x] Complete `docs/modules/dev/pages/webrtc.adoc` with the pinned SDP-extension grammar, data-channel labels,
  ControlPacket layouts, `WebState` bitmap/diff behavior, and mapping to Wolf `INPUT_PKT`.
- [x] Describe signaling `OPTIONS` / `POST` / `PATCH` / `DELETE`, complete server ICE gathering, session events,
  transport marker, and pause/resume/stop behavior.
- [x] Link the user and developer pages from the existing documentation navigation.
- [x] Record the existing limitations: no adaptive bitrate (REMB/TWCC-to-encoder bitrate requires a later event), no
  HDR/colorspace extension, stereo audio only, no WebSocket/WebCodecs fallback, and deferred browser UI/launcher API and
  cookie compatibility.

### Unit and pipeline verification

- [ ] Run the `[WEBRTC]` Catch2 tests from `build/tests`: SDP-extension round-trip; codec/PT selection using real Chrome
  and Firefox offer fixtures; ControlPacket-to-`INPUT_PKT` and `WebState` diff using pinned Rust-crate byte fixtures;
  and token hashing/lookup.
- [ ] Run the existing input/control tests in `testMoonlight.cpp` and `testControl.cpp` to verify the feedback-callback
  refactor retains ENet behavior.
- [ ] Run the pipeline test in the `testGSTPlugin.cpp` style, gated on `webrtcbin` availability: `videotestsrc` /
  `audiotestsrc` interpipe producers, server and loopback-browser `webrtcbin`s, offer/answer exchange, connected ICE,
  received video and audio RTP, a data-channel message reaching `handle_input`, and receiver PLI producing a keyframe.
- [ ] Set the test environment described by CI: `HOST_APPS_STATE_FOLDER`, `GST_PLUGIN_PATH` pointing to
  `libgstwaylanddisplay`, `XDG_RUNTIME_DIR`, and `RUST_LOG`; apply the existing hardware-dependent test gates for the
  environment.

### End-to-end release verification

- [ ] Run Wolf in Docker and pair a browser client using `curl` plus the existing PIN flow.
- [ ] Connect a small static test page or moonlight-web-stream's existing `web/stream` client to
  `/api/host/stream/webrtc` using the bearer-token contract.
- [ ] Verify video and stereo audio playback in Chrome.
- [ ] Verify video and stereo audio playback in Firefox.
- [ ] Verify keyboard, mouse, and gamepad input reaches the session.
- [ ] Verify rumble feedback returns to the browser.
- [ ] Verify lobby switching moves the WebRTC client to the intended producer.
- [ ] Verify `DELETE` pauses the session and a later `POST` resumes it.
- [ ] Verify a Moonlight client and a WebRTC client can coexist on Wolf.

### Build and formatting verification

- [x] Build both `wolf` and `wolftests` with C++20 and `WOLF_WEBRTC=ON`.
- [x] Build both `wolf` and `wolftests` with C++20 and `WOLF_WEBRTC=OFF` to verify the feature-disabled path.
- [ ] Keep the CI g++/clang and `BUILD_SHARED_LIBS=ON`/`OFF` matrix working.
- [ ] Run clang-format 18 on the touched C++ files and verify formatting against the repository's `.clang-format`.

## Completion gate

- [ ] User and developer documentation describes the delivered configuration, protocol, lifecycle, and limitations.
- [ ] Unit and pipeline verification passes in an appropriately configured environment.
- [ ] Chrome and Firefox playback, input, rumble, lobby switching, pause/resume, and Moonlight coexistence pass the
  end-to-end checks.
- [ ] Enabled and disabled builds, the compiler/shared-library matrix, and formatting checks pass.

## Files and references

Planned pages: `docs/modules/user/pages/webrtc.adoc` and `docs/modules/dev/pages/webrtc.adoc`.

Existing documentation and verification references:

- [Documentation navigation](../../modules/ROOT/nav.adoc), [manual build
  instructions](../../modules/dev/pages/manual_build.adoc), and [how Wolf
  works](../../modules/dev/pages/how-it-works.adoc).
- [CI build/test workflow](../../../.github/workflows/linux-build-test.yml).
- [Existing Moonlight tests](../../../tests/testMoonlight.cpp), [control tests](../../../tests/testControl.cpp), and
  [GStreamer plugin tests](../../../tests/testGSTPlugin.cpp).
- [Formatting configuration](../../../.clang-format).

New WebRTC fixtures and tests are planned in `tests/testWebRTC.cpp`; detailed protocol and media verification tasks are
owned by Phases 2 and 4.
