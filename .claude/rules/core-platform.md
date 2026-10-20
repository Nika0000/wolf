---
paths:
  - "src/core/**/*"
  - "src/fake-udev/**/*"
  - "src/moonlight-server/platforms/**/*"
---

Keep reusable interfaces in `src/core/src/core/` and implementations under
`platforms/all`, `platforms/linux`, or `platforms/unknown` as appropriate.
Update unknown-platform stubs with interface changes; keep server-only behavior
out of core. Follow existing target/export/link conventions in adjacent CMake.

Mouse/keyboard use the Wayland compositor; gamepads and pen/touch use inputtino.
Inspect the owning dependency before changing virtual-device or compositor
semantics. Do not patch FetchContent build trees or generated dependencies.

Preserve per-session input/container isolation, udev cleanup, and Docker/Podman
compatibility when changing hotplug behavior. Check device ownership and teardown
on early errors as well as normal exit. Add RAII consistent with nearby wrappers.
