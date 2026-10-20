# Phase 3 — Transport-independent control feedback

[Plan overview](../webrtc-native-streaming.md) · [Previous: Phase 2 — Protocol](phase-2-protocol.md) ·
[Next: Phase 4 — Media](phase-4-media.md)

Replace the ENet-specific feedback dependency in input handling with a callback so the same input path can return
control feedback over ENet or a WebRTC data channel. Preserve existing Moonlight behavior.

## Dependencies

- [x] Review existing ENet feedback encoding and the Unix API's `handle_input` call before changing the interface.

The pinned control-packet layouts from Phase 0 and the pure protocol fixtures from
[Phase 2](phase-2-protocol.md) can inform this review; they are not prerequisites for the refactor.

## Tasks

- [x] Define `ControlFeedbackFn = std::function<void(std::string_view plaintext)>` for input handling.
- [x] Replace `immer::box<std::shared_ptr<ENetPeer>> connected_client` in `control/input_handler.{hpp,cpp}` with the
  feedback callback. Cover the existing input entry point and the rumble, LED and adaptive-trigger feedback paths
  referenced at lines 22–55, 180, 192, 591–633 and 746–818 in the original plan.
- [x] Update ENet input dispatch in `control/control.cpp` to supply a callback that wraps
  `encrypt_and_send(plaintext, aes_key, peer)` (original reference: line 233).
- [x] Update the Unix API `handle_input` call in `api/endpoints.cpp` (original reference: line 624) to supply an
  empty feedback callback, preserving its current behavior when no peer is connected.
- [x] Keep rumble, LED and adaptive-trigger plaintext packet layouts unchanged so
  [Phase 4](phase-4-media.md) can send them on `moonlight.control` without transport-specific changes in input
  handling.
- [x] Keep this refactor narrow: use the existing `control::handle_input` path and avoid new global state or
  dependencies on the WebRTC server in input handling.

## Files and references

| File | Planned work |
| --- | --- |
| `src/moonlight-server/control/input_handler.hpp` | Declare the feedback callback and update input interfaces. |
| `src/moonlight-server/control/input_handler.cpp` | Route device feedback through the callback. |
| `src/moonlight-server/control/control.cpp` | Supply the ENet encryption/send adapter. |
| `src/moonlight-server/api/endpoints.cpp` | Adapt the Unix API input call. |
| `tests/testMoonlight.cpp`, existing `testControl` input tests | Verify existing input behavior remains intact. |

## Validation and completion

- [x] Run the existing input tests in `testMoonlight.cpp` and `testControl`; confirm keyboard, mouse and gamepad
  dispatch still use the existing input path.
- [x] Verify ENet feedback still uses the same encryption and sends the same rumble, LED and adaptive-trigger
  packets.
- [x] Verify an empty feedback callback is safe for the Unix API input path.
- [ ] Format touched C++ files with clang-format 18 (clang-format is not installed here; edits hand-formatted).
- [ ] Build `wolf` and `wolftests` with the refactored interface; retain both shared/static and clang/g++ build
  compatibility (built and tested with g++ shared only).
