# Wolf native WebRTC: web client handoff plan

Self-contained brief for building a browser client against Wolf's native WebRTC transport. It assumes no
access to the Wolf repo. Source of truth in Wolf: `docs/modules/dev/pages/webrtc.adoc` (wire contract) and
`docs/plans/webrtc-native-streaming.md` (server plan).

## 1. Status of the server (read first)

- Server side only. No browser UI, no app-list/launcher API, no cookie auth.
- Wire-compatible with the streaming client of `MrCreativ3001/moonlight-web-stream` (`web/stream/**`,
  `transport/webrtc.ts`). The client can be that code reused, or a reimplementation of the contract below.
- Implementation state: signaling/pairing endpoints and protocol helpers exist; media pipeline, lifecycle
  and build phases are written but some verification gates (real `webrtcbin`, browser tests) are still pending.
  Expect rough edges; test against a real build.
- Pinned upstream: `MrCreativ3001/moonlight-common-rust@bf323482e9a2b01c332661d902b7189f70ab5ce8`
  (`webrtc/offer.rs`, `answer.rs`, `header.rs`, control `packet.rs`). The browser gets SDP helpers from its
  uniffi/wasm bindings (`webrtcSessionOfferApply`, `webrtcSessionAnswerParse`).

## 2. Normal Moonlight session vs WebRTC session

| Aspect | Moonlight session | WebRTC session |
| --- | --- | --- |
| Client | Moonlight apps (native) | Any browser |
| Pairing | Multi-step HTTP pair (PIN, certs, mTLS on 47984) | `POST /api/webrtc/pair`, host approves PIN, returns bearer token |
| Auth afterwards | Client certificate (mTLS) | `Authorization: Bearer <token>` (server stores SHA-256 hash only) |
| Launch | HTTP `/launch` or `/resume`, then RTSP | One `POST` with SDP offer carrying app id and stream params |
| Session setup | RTSP (DESCRIBE/SETUP/ANNOUNCE) | WHEP-style SDP offer/answer, no RTSP |
| Video/audio transport | Custom RTP over UDP, custom FEC, AES encryption | Standard SRTP via ICE/DTLS (`webrtcbin`) |
| Control channel | ENet, AES-GCM, sequence-prefixed | Data channels over DTLS; no encryption layer, no ENet, no seq prefix |
| Input | ENet control packets | Same packet bytes, sent over several data channels (some unordered/lossy) |
| Keyboard/mouse buttons | Individual packets | Compact `WebState` bitmap (`0x7001`) diffed server-side, plus reliable `Keyboard` packets for overflow keys |
| Codec choice | Client/server negotiation via RTSP | Server picks from codecs in the browser's offer (H264, H265, AV1) |
| Audio | Up to 7.1 | Stereo Opus only |
| Candidates | n/a | Server does not trickle: all server candidates are in the answer |
| Stop/pause | Disconnect pauses, quit stops | `DELETE` or ICE disconnect/failure pauses; later `POST` resumes the same session |
| Coexistence | n/a | Browser and Moonlight clients can be connected at once (each its own paired client) |
| Server port | 47984 HTTPS / 47989 HTTP | `WOLF_WEBRTC_PORT`, default `47986` (HTTPS, self-signed by default) |

Server-side the browser session reuses Wolf's producers, virtual display, runner and input handling. Only the
consumer end differs: one GStreamer pipeline with `webrtcbin` instead of RTP/ENet senders.

## 3. Client requirements

### 3.1 Environment
- Secure context (HTTPS or `localhost`) for gamepad access and keyboard lock.
- Wolf's default cert is self-signed: the user must trust it (visit the Wolf origin once) before `fetch` works.
  Alternatively run Wolf with `WOLF_WEBRTC_HTTP_ONLY=true` behind a TLS-terminating proxy.
- If the client page origin differs from Wolf's, Wolf needs `WOLF_WEBRTC_ALLOWED_ORIGINS` (`*` or a list).
  Exposed CORS headers include `Location` and `Link`; allowed methods are POST, PATCH, DELETE, OPTIONS.
- Network: signaling TCP port plus the ICE UDP range (`WOLF_WEBRTC_UDP_PORT_MIN/MAX`) reachable; behind NAT
  Wolf needs `WOLF_WEBRTC_NAT_1TO1_IP`; optional `WOLF_WEBRTC_STUN` / `WOLF_WEBRTC_TURN`.

### 3.2 Gaps the client must cover (server does not provide)
- **App discovery.** There is no HTTP endpoint to list apps. `x-moonlight-app-id` must be a valid Wolf app id,
  which today is only visible via Wolf's Unix-socket API or config. Plan for a manual/configured app id, or
  request a launcher endpoint on the Wolf side (open follow-up).
- **Token storage.** The token is returned once; the client must persist it (e.g. localStorage/IndexedDB).
- **Single host.** `host-id` is ignored; there is one Wolf host per server URL.

### 3.3 Browser capabilities
- `RTCPeerConnection` with H264 (`packetization-mode=1` required), optionally H265/AV1; Opus audio.
- RTP header extension `playout-delay` support (Chrome-class). Set `jitterBufferTarget = 0` and
  `playoutDelayHint = 0` on receivers for low latency.
- Data channels: unordered/unreliable options, binary messages.
- Gamepad API, Pointer Lock, Keyboard Lock, Touch/Pointer events as needed.

## 4. Client flow

1. **Pair** (once): `POST {base}/api/webrtc/pair`, JSON `{"client_name": "..."}`. The request stays open
   until the host admin approves the PIN on the Wolf PIN page (link is logged by Wolf). Response
   `{"token": "..."}` with `Cache-Control: no-store`; `408` if pairing was cancelled. Show the user a
   "waiting for approval on the host" state; use a long fetch timeout.
2. **ICE servers**: `OPTIONS {base}/api/host/stream/webrtc` with the bearer token. Reply `200` with one
   `Link: <url>; rel="ice-server"[; username="..."][; credential="..."]` header per server. Parse (quoted
   strings escape `\` and `"`; ignore entries without `rel="ice-server"`). CORS preflight (no Authorization)
   gets `204` without Links.
3. **Offer**: create `RTCPeerConnection` with those ICE servers; add `recvonly` video and audio transceivers
   and a dummy data channel (`dummy`) so data channels are negotiated; `createOffer`/`setLocalDescription`.
   Append session-level attributes to the SDP (see 5.1).
4. **Send**: `POST {base}/api/host/stream/webrtc`, `Content-Type: application/sdp`, bearer token.
   Success is `201` with answer SDP and `Location: /api/host/stream/webrtc/{id}` (numeric id). Wait for ICE
   gathering on the server (up to a few seconds). Errors: `401` bad token, `415` wrong content type, `400`
   bad attributes, `404` unknown app id, `422` no usable codec, `503` WebRTC unavailable, `504` answer
   timeout, `500` answer failure.
5. **Answer**: `setRemoteDescription`; parse `x-moonlight-app-name` if present.
6. **Trickle client ICE**: `PATCH {Location}` with `Content-Type: application/trickle-ice-sdpfrag`, body
   `a=candidate:...` lines separated by `\r\n`; batch and flush about every 2 s until gathering completes.
   `204` on success. `If-Match: *` (ICE restart) returns `422`: unsupported.
7. **Control channels**: server opens reliable `moonlight.control`; client opens the input channels (5.2).
8. **Stop**: `DELETE {Location}` pauses the session on the server (session and app keep running). A later
   `POST` resumes it. Only one stream per client; a new `POST` invalidates older stream ids.
9. **Reconnect**: on ICE `failed`/`disconnected`, redo steps 3 to 6 with a fresh `POST` (no ICE restart).

## 5. Wire details

### 5.1 SDP attributes (session level, `a=x-moonlight-*:<value>`)
Offer: `app-id` (u32, required); `mode` = `WxHxFPS` e.g. `1920x1080x60` (required); `bitrate` kbit/s
(required); `hdr` `0|1` (default 0); `local-audio-play-mode` `0|1` (default 1); `preferred-codec` bitmask of
Moonlight `VIDEO_FORMAT_*` (H264 `0x0001`, H264 4:4:4 `0x0004`, H265 `0x0100`, H265 Main10 `0x0200`,
H265 RExt 4:4:4 8/10 `0x0400`/`0x0800`, AV1 Main8 `0x1000`, AV1 Main10 `0x2000`, AV1 4:4:4 8/10
`0x4000`/`0x8000`); `preferred-audio` (u32); `host-id` (ignored). Booleans must be exactly `0` or `1`.
Answer: `app-name` (free text). `x-moonlight-microphone` is never sent (no microphone passthrough).

Media: server reuses the browser's offered payload types. H264 entries without `packetization-mode=1` are
skipped. Opus 48 kHz stereo with `minptime=10;useinbandfec=1`. Playout-delay extension (min=max=0) on RTP.
Optional FlexFEC (`flexfec-03`, PT 49). HDR is signalled only via the `HdrMode` control packet; the
colorspace extension is not sent.

### 5.2 Data channels
| Label | Opened by | Mode |
| --- | --- | --- |
| `moonlight.control` | server | reliable, ordered; all server-to-client feedback |
| `moonlight.control.mouseAbsolute` | client | unordered, `maxRetransmits: 0` |
| `moonlight.control.mouse` | client | unordered, `maxPacketLifeTime: 30` |
| `moonlight.control.keysCompact` | client | unordered, `maxRetransmits: 0` (WebState) |
| `moonlight.control.keys` | client | reliable, ordered (Keyboard packets for VK 0 or above 256) |
| `moonlight.control.touch` | client | reliable, ordered |
| `moonlight.control.controller` | client | unordered, `maxRetransmits: 0` |

Server accepts any label starting `moonlight.control.` and treats all messages the same. Binary only; drop
sends when `bufferedAmount` is high.

### 5.3 Packet framing
Each message is one packet: `type u16 LE | length u16 LE (bytes after this field) | payload`.
- Client to server: input `0x0206` (Moonlight input structs, same bytes as native clients; inner
  `data_size` is big-endian u32, then input type LE u32 and body), request IDR `0x0302` (payload `00 00`),
  **WebState `0x7001`**.
- Server to client: rumble `0x010b`, termination `0x0109`, HDR mode `0x010e`, rumble triggers `0x5500`,
  motion `0x5501`, RGB LED `0x5502`, adaptive triggers `0x5503`.
- Keyboard: VK codes are plain Windows VK (no `0x8000` bit), `flags=0`, modifiers
  `SHIFT=1 CTRL=2 ALT=4 META=8`. Mouse buttons `1 left, 2 middle, 3 right, 4 X1, 5 X2`.
- **WebState** (38 bytes): `01 70 | 22 00 | seq u16 BE | 32-byte bitmap`. Bit index = `vk - 1` for VK 1..256,
  byte `i/8`, bit `i%8` LSB first. Mouse buttons are VKs `0x01, 0x02, 0x04, 0x05, 0x06` in the same bitmap.
  Sequence: starts 0, increments per send, wraps to 1 at `>= 0xFFFE`; server drops `seq <= last` when the
  difference is under 1000. Server diffs against previous state (downs then ups, ascending VK) and
  synthesizes Keyboard/MouseButton events, so the client should always send the *full* current state.
- Termination: long code `09 01 | 04 00 | 80 03 00 23` is a graceful end; show a "session ended" state.
- Rumble payload: `unused u32 | controller u16 | low u16 | high u16` (all LE); apply with
  `gamepad.vibrationActuator.playEffect`.

Fixtures for all of the above are in `docs/modules/dev/pages/webrtc.adoc` of the Wolf repo; copy them into
client unit tests.

## 6. Limitations to design around
No adaptive bitrate (bitrate fixed at `POST`), stereo audio only, no HDR colorspace extension, no
WebSocket/WebCodecs fallback, no cookie auth, no ICE restart, no microphone, no app list API.

## 7. Suggested client work breakdown
1. Config + connection screen: Wolf base URL, trust-cert guidance, stored token, app id input.
2. Pairing UI with long-poll state, error handling (`408`, network, CORS).
3. Signaling module: OPTIONS/Link parser, POST/PATCH/DELETE, error mapping, trickle batching.
4. Peer connection: transceivers, dummy channel, SDP attribute injection, codec preference ordering,
   latency hints on receivers.
5. Control layer: packet codecs (framing, WebState bitmap + sequence, input structs, feedback decoders)
   with fixture tests.
6. Input capture: keyboard (lock), mouse (pointer lock, absolute vs relative), touch, gamepad polling,
   rumble feedback.
7. Lifecycle: stats/overlay, pause on tab hidden/DELETE, reconnect with fresh POST, termination handling.
8. Validation matrix: Chrome and Firefox, H264/H265/AV1, HDR on/off, reconnect/resume, concurrent
   Moonlight client, reverse-proxy/HTTP-only mode, NAT with fixed UDP range.

## 8. Open questions for the Wolf side
- Add an authenticated app-list endpoint to the WebRTC server? (needed for any real UI)
- Cookie auth compatibility with moonlight-web-stream's UI, if its client is reused unmodified?
- Adaptive bitrate event from REMB/TWCC to the encoder?

## 9. Ports and endpoints reference

### 9.1 Ports
| Port | Proto | Used by | Notes |
| --- | --- | --- | --- |
| `47986` (`WOLF_WEBRTC_PORT`) | TCP | **WebRTC**: pairing + signaling | HTTPS with Wolf's self-signed cert unless `WOLF_WEBRTC_HTTP_ONLY=true` |
| `WOLF_WEBRTC_UDP_PORT_MIN..MAX` | UDP | **WebRTC**: ICE/SRTP/DTLS/SCTP | Unset means ephemeral ports; pin and forward the range in production |
| `47984` | TCP | Moonlight HTTPS (mTLS) | Not used by the browser client |
| `47989` | TCP | Moonlight HTTP | Not used by the browser client |
| `48010` | TCP | Moonlight RTSP | Not used by the browser client |
| `47999` | UDP | Moonlight control (ENet) | Not used by the browser client |
| `48100` / `48200` | UDP | Moonlight video / audio ping | Not used by the browser client |

The browser client only ever needs the signaling port and the ICE UDP range. The Moonlight ports can stay
open for native clients; both transports run at the same time.

### 9.2 HTTP endpoints (all on the WebRTC port)
| Method + path | Auth | Request | Success | Errors |
| --- | --- | --- | --- | --- |
| `POST /api/webrtc/pair` | none | JSON `{"client_name": "..."}` | `200` JSON `{"token": "..."}`, `Cache-Control: no-store`; held open until the host approves the PIN | `400` bad body, `408` cancelled |
| `OPTIONS /api/webrtc/pair` | none | CORS preflight | `204` | |
| `OPTIONS /api/host/stream/webrtc` | Bearer | none | `200`, `Accept-Post: application/sdp`, `Link` header per ICE server | `401` |
| `OPTIONS /api/host/stream/webrtc` (preflight: has `Access-Control-Request-Method`, no `Authorization`) | none | | `204`, CORS headers only | |
| `GET /api/host/stream/webrtc` | n/a | | | `405` |
| `POST /api/host/stream/webrtc` | Bearer | `application/sdp` offer | `201`, answer SDP, `Location: /api/host/stream/webrtc/{id}` | `400`, `401`, `404`, `415`, `422`, `503`, `504`, `500` |
| `PATCH /api/host/stream/webrtc/{id}` | Bearer | `application/trickle-ice-sdpfrag` | `204` | `401`, `404` (unknown id or not your stream), `415`, `422` (`If-Match: *`) |
| `DELETE /api/host/stream/webrtc/{id}` | Bearer | none | `200`, session paused | `401`, `404` |
| any other `GET` | n/a | | | `404` |

CORS (when the origin is allowed): `Access-Control-Allow-Methods: POST, PATCH, DELETE, OPTIONS`,
`Access-Control-Expose-Headers: Location, Link`, `Access-Control-Max-Age: 600`; `Authorization` and
`Content-Type` are allowed request headers.

### 9.3 Server settings (environment variables on the Wolf container)
`WOLF_WEBRTC_ENABLED` (default `true`), `WOLF_WEBRTC_PORT` (`47986`), `WOLF_WEBRTC_HTTP_ONLY` (`false`),
`WOLF_WEBRTC_ALLOWED_ORIGINS` (comma list or `*`, empty by default), `WOLF_WEBRTC_UDP_PORT_MIN` /
`WOLF_WEBRTC_UDP_PORT_MAX` (both or neither), `WOLF_WEBRTC_NAT_1TO1_IP`, `WOLF_WEBRTC_STUN`
(`stun://host:port`), `WOLF_WEBRTC_TURN` (`turn://user:pass@host:port`). Build option: `WOLF_WEBRTC`
(default ON on Linux); runtime needs the GStreamer `webrtcbin` element (gst-plugins-bad + libnice).
Pipeline overrides live in `config.toml` under `[gstreamer.webrtc]`.

### 9.4 Server-side concepts the client may meet
- Bearer tokens are stored as SHA-256 hashes on the paired client; unpairing a browser from Wolf's Unix-socket
  API revokes its token (next request gets `401`, so re-pair).
- Each paired browser is a normal paired client with its own app state folder.
- One running session per client. A `POST` while a Moonlight session of the same client exists is refused
  (`404 Unable to start the app`).
- Session pause on `DELETE` or ICE failure; the app, display and runner keep running until Wolf stops the session.

## 10. Documentation map and what to attach to the other repo

### 10.1 Must attach (minimum viable handoff)
1. `docs/plans/webrtc-web-client-handoff.md` (this file).
2. `docs/modules/dev/pages/webrtc.adoc`: the wire contract and all byte fixtures (packets, `WebState`, SDP
   offer, `Link` header). Needed for client unit tests.
3. `docs/modules/user/pages/webrtc.adoc`: deployment, env vars, pairing, networking.

### 10.2 Strongly recommended
4. `docs/modules/protocols/pages/control-specs.adoc` and `input-data.adoc`: framing and the exact input
   packet layouts (keyboard, mouse move/scroll, touch, pen, controller) that the data channels carry.
5. `docs/plans/webrtc-native-streaming.md`: server-side design decisions, phase list, known limitations.

### 10.3 Optional
6. `docs/plans/webrtc-native-streaming/phase-4-media.md`, `phase-6-http-auth.md`: media negotiation details
   and auth/signaling rationale.
7. `docs/modules/protocols/pages/http-pairing.adoc`, `rtsp.adoc`, `rtp-video.adoc`, `rtp-opus.adoc`: only to
   understand the Moonlight flow being replaced; the browser client does not implement them.
8. Upstream reference (public, not in Wolf): `MrCreativ3001/moonlight-web-stream`
   (`web/stream/transport/webrtc.ts`, `web/stream/**`) and `MrCreativ3001/moonlight-common-rust@bf323482`
   (`webrtc/offer.rs`, `answer.rs`, `header.rs`, control `packet.rs` and `packet_tests.rs`). The tests there
   are the source of the byte fixtures.

### 10.4 Do not attach
Source files (`src/**`), `tests/**`, and the repo's `CLAUDE.md`/`AGENTS.md`: not needed, and the
`moonlight-web-stream/` checkout in the Wolf tree is just a vendored copy of the public upstream.
