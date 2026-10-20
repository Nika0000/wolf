# Wolf working contract

Wolf is a Linux-first C++20 Moonlight streaming server. Read relevant sections of
`AGENTS.md` for deeper details. User instructions take priority; preserve uncommitted changes.

## Scope and token budget
- Establish outcome, constraints, and affected files. Act directly on small changes;
  keep a short plan for multi-step work and finish the authorized task.
- Search paths, then symbols: `rg --files <subtree>`, `rg -n <symbol> <paths>`.
  Read relevant functions/callers/tests. Widen only for missing evidence.
- Batch independent searches; retain findings as `path:line` pointers. Stop exploring
  when implementation and verification are clear. Avoid full directory/log/transcript dumps.
- Use Sonnet for implementation. Use `wolf-scout` (Haiku) for bounded unfamiliar lookups
  that save substantial reading; `wolf-reviewer` (Sonnet) for substantive risk/requested review.
  Supply scope, known findings, and a stop condition. Avoid overlapping agents and trivial delegation.
- Optional RTK summarizes noisy commands; native tools are the fallback. Use exact source/raw
  targeted diffs for decisions, inspect saved failures as needed, and preserve check exit status.
- With Graphify installed and a current graph, query unfamiliar relationships once and confirm
  in source; update after relevant source changes. Missing/stale graphs must not block work.

## Repository boundaries
- `src/moonlight-protocol/`: stateless packets, crypto, FEC, RTSP; no server dependencies.
- `src/core/src/core/`: reusable interfaces; `src/core/src/platforms/{all,linux,unknown}/`:
  implementations/stubs. New platform APIs need unknown-platform stubs.
- `src/moonlight-server/`: config/events/sessions/runners/API; `streaming/`, `gst-plugin/`,
  `audio/`: encoding/transport. Keep Unix-socket API distinct from Moonlight REST.
- `src/gst-video-context/`: GStreamer context; `src/fake-udev/`: Linux hotplug;
  `tests/`: Catch2/fixtures; `cmake/`, `docker/`, `docs/`: build/runtime/documentation.
- Mouse/keyboard go directly to Wayland; gamepad/pen/touch use inputtino; displays use
  gst-wayland-display. Check pinned companion code and Wolf wrappers before changing behavior.
  Never patch fetched/generated files.

## Clean code
- Match neighboring names, APIs, errors, ownership, and helpers. Keep diffs narrow;
  avoid speculative abstractions, new dependencies, and unrelated refactors.
- Prefer pure functions/immutable inputs. Treat `immer::atom` snapshots as read-only;
  publish replacement values. No new mutable globals or shared in-place mutations.
- Coordinate via `EventBusType`; events: `events/events.hpp`, reflection: `reflectors.hpp`.
  Use reflect-cpp for config/API/event serialization.
- Preserve RAII, callback lifetime, and C/GStreamer ownership. Follow `.clang-tidy` and
  `.clang-format` (2 spaces, 120 columns; CI: version 18). Edit/Write hooks format
  eligible C/C++ files when available; manually format Bash-based edits.

## Verification and continuity
- Reuse the CMake cache/toolchain; configure C++20 only when needed. Build affected targets
  and run relevant Catch2 selectors from `build/tests`; use `/wolf-verify` for commands/env/gates.
  Add useful regression coverage, broaden for shared changes/failures, and preserve
  hardware gates, clang/g++, and shared/static support. Missing prerequisites are gaps.
- At long-task milestones and before compaction, update the hook-advertised checkpoint
  (max 4,000 characters): goal, constraints, decisions, owned files, checks, next action.
  `/wolf-checkpoint` supplies the template. Reconcile restored notes with current requests/diffs.
- Report outcome, actual checks, and limitations concisely. Distinguish facts from assumptions;
  never claim formatting/build/tests passed without running them.
