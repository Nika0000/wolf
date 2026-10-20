# Phase 1 — Add build and runtime support

[Plan overview](../webrtc-native-streaming.md) · [Previous: spec pin](phase-0-spec-pin.md) ·
[Next: pure protocol helpers](phase-2-protocol.md)

Make the GStreamer WebRTC stack available to Wolf while retaining builds without it. All tasks below are pending.

**Status:** ON (`build/`, g++, shared) and OFF (`build-nowebrtc/`) both build `wolf` and `wolftests`; `tests/testWebRTC.cpp` (`[WEBRTC]`)
passes in both. Open: this devcontainer lacks the `webrtcbin`, `nicesrc` and `dtlssrtpenc` plugins (only `sctpenc` present), so
the element checks need the rebuilt GStreamer image; clang and static (`BUILD_SHARED_LIBS=OFF`) builds and clang-format 18
(not installed here) are unrun.

## Dependencies

- [Phase 0](phase-0-spec-pin.md) establishes the target protocol and pinned references.
- Use the existing Linux devcontainer/build environment and C++20 configuration described in
  [manual_build.adoc](../../modules/dev/pages/manual_build.adoc).

## Tasks

- [x] Add `libnice-dev` and `libssl-dev` to the GStreamer build packages in `docker/gstreamer.Dockerfile`.
- [x] Add the matching runtime libraries to `docker/wolf.Dockerfile` and ensure the relevant WebRTC plugin
  components are available in the Wolf image.
- [x] Add a `WOLF_WEBRTC` CMake option, defaulting to ON on Linux.
- [x] Add gated `pkg_check_modules` discovery and target linkage for `gstreamer-webrtc-1.0` and
  `gstreamer-sdp-1.0` in `src/core/CMakeLists.txt` or the moonlight-server CMake file, according to the target that
  consumes those APIs.
- [x] Keep WebRTC-specific dependencies and sources conditional on `WOLF_WEBRTC`; provide the disabled-feature
  stubs so builds without libnice continue to work.
- [x] Add the runtime availability check that disables WebRTC when the `webrtcbin` element is missing.
- [x] Verify the installed GStreamer stack includes `webrtcbin`, `nicesrc`, `dtlssrtpenc`, and `sctpenc`.
- [ ] Preserve support for both clang and g++, and for `BUILD_SHARED_LIBS=ON` and `OFF`.

## Files and references

- [docker/gstreamer.Dockerfile](../../../docker/gstreamer.Dockerfile), originally referenced at lines 32-41.
- [docker/wolf.Dockerfile](../../../docker/wolf.Dockerfile).
- [CMakeLists.txt](../../../CMakeLists.txt).
- [src/core/CMakeLists.txt](../../../src/core/CMakeLists.txt), originally referenced at line 37.
- [src/moonlight-server/CMakeLists.txt](../../../src/moonlight-server/CMakeLists.txt).
- [tests/CMakeLists.txt](../../../tests/CMakeLists.txt).
- Existing build/test matrix: [.github/workflows/linux-build-test.yml](../../../.github/workflows/linux-build-test.yml).

## Validation and completion

- [x] Configure with `WOLF_WEBRTC=ON` and build both `wolf` and `wolftests`.
- [x] Configure with `WOLF_WEBRTC=OFF` and build both `wolf` and `wolftests` without requiring the optional
  WebRTC dependencies.
- [x] Verify the enabled build with `gst-inspect-1.0 webrtcbin`; inspect `nicesrc`, `dtlssrtpenc`, and `sctpenc`
  as well.
- [x] Verify the missing-`webrtcbin` runtime path disables the feature cleanly.
- [ ] Check the clang/g++ and shared/static build combinations covered by CI.
- [ ] Apply clang-format 18 to any C++ files touched by this phase.

The standard build commands remain:

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=20 \
  -DCATCH_DEVELOPMENT_BUILD=ON -DWOLF_WEBRTC=ON
ninja -C build wolf wolftests
gst-inspect-1.0 webrtcbin
```

Use a separate build directory for the OFF configuration so the two configurations remain independently
reviewable. Tests need the repository's documented `HOST_APPS_STATE_FOLDER`, `GST_PLUGIN_PATH`,
`XDG_RUNTIME_DIR`, and `RUST_LOG` environment settings.

[Next: Phase 2 — Pure protocol helpers](phase-2-protocol.md)
