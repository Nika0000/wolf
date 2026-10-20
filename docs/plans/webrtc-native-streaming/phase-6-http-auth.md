# Phase 6 — HTTP signaling and browser authentication

[Plan index](../webrtc-native-streaming.md) · [Previous: Phase 5 — Lifecycle and events](phase-5-lifecycle-events.md) · [Next: Phase 7 — Docs and validation](phase-7-docs-validation.md)

## Goal

Expose the pinned moonlight-web-stream signaling protocol on a separate HTTP server and authenticate browsers with PIN
pairing that issues a bearer token. Reuse Wolf's paired clients, settings, and session lifecycle.

## Dependencies

- [Phase 0](phase-0-spec-pin.md) pins the external signaling and SDP contract.
- [Phase 2](phase-2-protocol.md) supplies SDP-extension parsing and serialization.
- [Phase 4](phase-4-media.md) supplies codec/PT negotiation, complete ICE gathering, and the answer SDP.
- [Phase 5](phase-5-lifecycle-events.md) supplies the session event and pause/resume/stop behavior.
- [Phase 1](phase-1-build.md) supplies feature gating and runtime dependencies.

## Tasks

### Server and configuration

- [x] Add a separate Simple-Web-Server instance under `src/moonlight-server/webrtc/`, reusing the existing dependency
  and server patterns in `rest/servers.cpp`.
- [x] Serve HTTPS on a configurable port using Wolf's server certificate; document the secure context needed for browser
  gamepad and keyboard lock.
- [x] Provide an optional plain-HTTP mode for deployment behind a reverse proxy.
- [x] Add CORS headers for configured origins.
- [x] Keep this server separate from the Moonlight REST server and the Unix-socket API, and start it from `wolf.cpp`
  with the feature's build/runtime availability checks.
- [x] Add optional configuration and defaults for the server port, certificate use, HTTP mode, and allowed origins.
- [x] Add the STUN/TURN list, ICE UDP port range, and NAT 1:1 IP configuration; pass the network settings to the
  `webrtcbin` ICE agent.
- [x] Return the same ICE-server list used by the media path in signaling `OPTIONS` responses.

### PIN pairing and tokens

- [x] Implement `POST /api/webrtc/pair` accepting `{client_name}` and firing the existing `events::PairSignal` flow.
- [x] Reuse the existing Wolf API/UI PIN-entry flow and return a random 32-byte token once pairing succeeds.
- [x] Store only `sha256(token)`; add optional `web_token_hash` to `wolf::config::PairedClient` and leave `client_cert`
  empty for browser clients.
- [x] Derive `get_client_id` from `web_token_hash` when present, preserving certificate-based identity for existing
  paired clients.
- [x] Reuse the paired-client list, per-client `ClientSettings`, and `app_state_folder` so browser clients appear in the
  Unix API's paired-client list and use its existing unpair operation.
- [x] Authenticate signaling requests with `Authorization: Bearer <token>` and resolve the token hash to its
  `PairedClient`.
- [ ] Keep cookie compatibility with moonlight-web-stream's client deferred to later client work.
- [x] Add token-hashing and lookup coverage in the `[WEBRTC]` Catch2 tests.

### WHEP-style signaling

- [x] Map moonlight-web-stream's `host_id` to a fixed Wolf host and `app_id` to Wolf's app id.
- [x] Implement `OPTIONS /api/host/stream/webrtc`, returning ICE servers as `Link` headers.
- [x] Implement `POST /api/host/stream/webrtc` with `application/sdp`; parse the pinned SDP-extension stream parameters
  (`app_id`, width, height, fps, bitrate, hdr, `preferred_codecs`, and the remaining pinned fields).
- [x] From authenticated `POST`, resolve the app and create or resume the session through Phase 5, fire `StreamSession`,
  then dispatch `WebRTCSession` with the offer and negotiated media parameters.
- [x] Return `201` with the answer SDP and a `Location` header for the session resource; include all server candidates
  in the answer and do not add server trickling.
- [x] Implement `PATCH /api/host/stream/webrtc/{id}` with `application/trickle-ice-sdpfrag` to deliver client ICE
  candidates.
- [x] Implement `DELETE /api/host/stream/webrtc/{id}` to fire `PauseStreamEvent`, preserving resume on a later `POST`.

## Completion gate

- [ ] PIN pairing returns a token once; configuration persists only its hash; token lookup resolves the intended client.
- [ ] Existing paired-client listing, client settings, app state, and unpair behavior work for browser clients.
- [ ] Authenticated `OPTIONS`, `POST`, `PATCH`, and `DELETE` implement the pinned signaling contract, including content
  types, headers, and complete server candidates in the answer.
- [ ] HTTPS and reverse-proxy HTTP modes, configured CORS origins, and ICE-server/port-range/NAT settings are usable
  through the server and media paths.
- [ ] Token unit tests pass; existing certificate-pairing and Moonlight paths continue to work.

## Files and references

Planned files: `src/moonlight-server/webrtc/{server,endpoints}.{hpp,cpp}` and token tests in `tests/testWebRTC.cpp`.

Existing files:

- [Server patterns](../../../src/moonlight-server/rest/servers.cpp) and [PairSignal / launch
  flow](../../../src/moonlight-server/rest/endpoints.hpp).
- [PairedClient model](../../../src/moonlight-server/state/serialised_config.hpp) (original line 37), [runtime
  config](../../../src/moonlight-server/state/config.hpp), [TOML
  loading](../../../src/moonlight-server/state/configTOML.cpp), and
  [defaults](../../../src/moonlight-server/state/default/config.include.toml).
- [API endpoints](../../../src/moonlight-server/api/endpoints.cpp) and [server
  startup](../../../src/moonlight-server/wolf.cpp).

Pinned external references from Phase 0: `moonlight-web-stream/src/api/mod.rs:102-108` and
`src/api/stream/webrtc/mod.rs:96-768`. Resolve against the pinned revisions, rather than treating these source-line
references as stable.

## Implementation status (no `webrtcbin` here; built with `WOLF_WEBRTC=OFF` only)

Tasks are checked when implemented and compiled; the completion gate stays open because the endpoints were never
served by a live `webrtcbin` build (the server only starts when `streaming::webrtc::is_available()`).

- `webrtc/{helpers,endpoints,server}.{hpp,cpp}`: pure helpers (settings, bearer, CORS, ICE `Link`) and the
  signaling/pairing endpoints, templated over HTTP/HTTPS. Started from `wolf.cpp` in its own thread.
- Settings come from `WOLF_WEBRTC_*` environment variables, like Wolf's ports: `ENABLED` (default true), `PORT`
  (47986), `HTTP_ONLY`, `ALLOWED_ORIGINS` (comma list or `*`), `STUN`, `TURN`, `UDP_PORT_MIN`/`UDP_PORT_MAX`,
  `NAT_1TO1_IP`. The same `events::WebRTCIceConfig` feeds the `OPTIONS` `Link` headers and webrtcbin.
  No config file changes, hence no config version bump.
- `Server<HTTPS>` takes `require_client_cert` (default true, Moonlight unchanged); the browser server passes false.
- `PairedClient::web_token_hash` (hex SHA-256) identifies browser clients: `get_client_id` hashes it when set,
  `pair`/`unpair` compare by id (all browser clients have an empty `client_cert`), certificate lookup skips them and
  the Unix API settings update keeps the hash. `client_name` is only logged, `PairedClient` has no name field.
- Resume: a client with a running WEBRTC session gets a `PauseStreamEvent` for the stale consumer and a new
  consumer on the *same* session (same display, runner, devices, producer); the new offer's resolution is ignored then.
  Moonlight's resume swaps in a new session id, which interpipe producer names make unsafe to copy here.
- `OPTIONS` without credentials is only answered for a CORS preflight (no `Link` headers); `DELETE` answers `200`.
- Limitations: `POST` blocks an I/O thread (pool of 4) for up to 25 s waiting for the answer; the pairing request
  stays open until the PIN is entered; `app_id` must be a Wolf app in the Moonlight profile; `host_id` is ignored.
- Checks: `wolf`/`wolftests` build clean (g++, `WOLF_WEBRTC=OFF`, shared); `[WEBRTC]` passes (token hash/lookup/id,
  bearer, CORS, `Link`, settings). Other non-GST/Docker tests unchanged (same known AV1 and hardware failures). Not
  formatted with clang-format 18 (not installed); not built with `WOLF_WEBRTC=ON`, static or clang.
