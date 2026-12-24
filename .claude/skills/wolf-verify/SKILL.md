---
name: wolf-verify
description: Build or test Wolf in the Fedora container. Use after source, CMake or test changes, or when asked to validate.
---

Nothing compiles natively here. Everything goes through one script (Docker inside WSL):

```sh
bash .claude/scripts/wolf-dev.sh build [target]    # incremental, default: wolf
bash .claude/scripts/wolf-dev.sh test [selector]   # builds wolftests, then all tests or a Catch2 selector
bash .claude/scripts/wolf-dev.sh image             # once, or after docker/wolf.Dockerfile dependencies change
```

Run `image` and first builds in the background. Pick the narrowest selector; if unsure, run everything.

| Changed | Selector |
| --- | --- |
| `src/moonlight-protocol`, `rest/`, `rtsp/` | `"[MoonlightProtocol]"`, `"[HTTP]"`, `"[RTSP]"`, `"[Crypto]"` |
| `api/`, `events/`, `sessions/` | `"[API]"` |
| `state/`, config | `"[LocalState]"`, `"[serialization]"` |
| `gst-plugin/`, `streaming/` | `"[GSTPlugin]"` |
| shared headers, CMake, `src/core` | none (all tests) |

Success prints one line. Failure prints the first errors; read `.tmp-local/wolf-dev.log` only around them.

Not covered: Docker, NVIDIA, uinput and uhid tests are off, and only g++ with static libraries is built
(CI also does clang and shared). Say so when a change touches those areas.
