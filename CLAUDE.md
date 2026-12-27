# Wolf working contract

Wolf is a Linux-first C++20 Moonlight streaming server. This checkout is a fork of `games-on-whales/wolf`.
`AGENTS.md` is upstream's reference: do not read it whole. Grep its headings and read the section you need
(Companion repositories, Build & test, Architecture, How a stream works, Code map, Runtime configuration).

## Finding things
- Grep with a path filter first, then read that line range. For who publishes or handles an event, grep the
  event name across `src`.
- graphify's C++ graph misses event-bus links and `namespace::` calls: never take callers from it. Use it for
  the files a header change reaches (`graphify affected "sessions.hpp"`), after `graphify update .`.
- Lookups that need much reading: the `Explore` agent (Haiku).
- Run shell work in Bash so rtk compresses it. `git show ref:path` needs `MSYS_NO_PATHCONV=1`.

## Build and test
Nothing compiles natively on this Windows host. Use `bash .claude/scripts/wolf-dev.sh build|test`
(`/wolf-verify`). Never claim a build or test passed without running it.

## Layout
- `src/moonlight-protocol`: stateless packets, crypto, FEC, RTSP; no server dependencies.
- `src/core`: reusable platform interfaces in `platforms/{all,linux,unknown}`; new platform APIs need
  `unknown` stubs.
- `src/moonlight-server`: config, events, sessions, runners, streaming, gst-plugin, audio. The Unix-socket
  API (`api/`) is separate from Moonlight REST (`rest/`).
- `src/fake-udev`, `src/gst-video-context`, `tests/` (Catch2).
- Mouse and keyboard go to the Wayland compositor; gamepad, pen and touch use inputtino; displays use
  gst-wayland-display. Check those companion repos before changing behaviour; never patch fetched code.

## Code
- Match neighbouring names, errors and ownership. Narrow diffs; no speculative abstractions or new dependencies.
- Immutable style: `immer::atom` snapshots are read-only, publish replacements. No new mutable globals.
- Cross-component behaviour goes through the event bus (`events/events.hpp`, `reflectors.hpp`);
  serialization uses reflect-cpp.
- clang-format 18, 120 columns. A hook formats Edit/Write under `src/`; after Bash edits run
  `uvx clang-format@18.1.8 -i <files>`.
