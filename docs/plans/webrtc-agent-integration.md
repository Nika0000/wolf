# Plan: WebRTC streaming through the SpaceRun agent

Status: all steps done. Code is untested (no bun in the dev container): run `bun run check` in `spacerun-runtime/`.
Step 6 is documented in `apps/agent/deploy/WEBRTC.md`.
Wolf side is done (`transport: "webrtc"` on `POST /api/v1/sessions/create`). The server takes the transport as
`?transport=webrtc` on `/v1/play/connect` (a body would break existing clients) and builds the URL from
`WEBRTC_SIGNALING_URL`. Paths are relative to `spacerun-runtime/`.

## Goal

A browser member of a SpaceRun session streams over Wolf's WebRTC server without pairing. The agent creates the Wolf
session over the Unix socket as it does for Moonlight, and hands the browser a per-session bearer token.

## Wolf contract (already available)

- `POST /sessions/create` with `transport: "webrtc"` returns `{session_id, webrtc_token}`. No `client_id`.
- `aes_key`, `aes_iv`, `rtsp_fake_ip`, `client_ip` are still required by the schema but unused for WebRTC, send the
  existing values.
- The browser calls Wolf's signaling endpoint (`/api/host/stream/webrtc`) with `Authorization: Bearer <token>`. The
  `POST` offer attaches to the existing session; `DELETE` pauses it; a new `POST` resumes it.
- The token is valid only while that Wolf session exists. Stopping the session revokes it.

## Changes

1. `apps/agent/src/wolf/types.ts`: add `transport?: "moonlight" | "webrtc"` to `CreateSessionRequest`, and a
   `CreateSessionResponse = {session_id: string; webrtc_token?: string}`.
2. `apps/agent/src/wolf/client.ts`: `createSession` returns `CreateSessionResponse` (today it types only `session_id`).
3. `packages/protocol/src/index.ts` (`session.attach`):
   - request: optional `transport: "moonlight" | "webrtc"` (default `moonlight`, so old servers keep working);
   - reply: optional `webrtcToken`, next to `wolfSessionId`.
4. `apps/agent/src/sessions/manager.ts` `attach()` (line ~421):
   - pass `transport` through to `createSession`;
   - for `webrtc`, skip the IP-specific parts (`clientIp` becomes optional in the message; keep
     `clientIpOverride` handling only for `moonlight`);
   - return `webrtcToken` in the reply; keep `members` as `memberId -> wolf session id`. The token is never stored
     or logged (same rule as the agent API key);
   - `detachMember`, lobby join/leave and `stopSession` are unchanged. A re-attach already stops the previous Wolf
     session, which now also revokes that member's old token.
5. Server (`apps/server`, `spec/PROTOCOL.md`):
   - `POST /v1/play/connect` accepts the transport; for `webrtc` it returns `{connection: {transport, url, token}}`
     where `url` is Wolf's signaling URL as reachable from the browser;
   - document `session.attach` fields and the new connection shape in `spec/PROTOCOL.md`.
6. Reachability: decide how the browser reaches Wolf's WebRTC port (direct on the host, or a reverse proxy with
   `WOLF_WEBRTC_HTTP_ONLY=true`), plus the ICE UDP range and `WOLF_WEBRTC_NAT_1TO1_IP` for the public address. This is
   deployment config (`apps/agent/deploy`), not code.

## Edge cases to decide while implementing

- Solo sessions: one member, one token. Lobby sessions: one token per member, each in its own Wolf session.
- Idle timeout: `idle_timeout_seconds` applies as before; confirmed: WebRTC input calls `handle_input`, which updates `last_input_at_ns` for the watchdog.
- Agent restart: tokens only exist in Wolf's memory and in the reply, so after a restart the member must call connect
  again. The existing reconcile of `listSessions` is enough, nothing to persist.
- Mixed members in one lobby (Moonlight and browser) should work, since `joinLobby` only needs the Wolf session id.
  Verified in source: `lobbies.cpp` joins by session id and switches devices and the producer; the WebRTC pipeline handles
  `SwitchStreamProducerEvents` and its input goes through `handle_input` (see `streaming/webrtc.cpp`).

## Tests

- `wolf/client.test.ts`: request carries `transport`, response exposes `webrtc_token`.
- `sessions/manager.test.ts`: webrtc attach returns `webrtcToken`, does not use `clientIp`, re-attach stops the old
  session; moonlight attach is unchanged.
- Protocol schema tests for the new optional fields.
- Manual: real Wolf, `curl` the sessions/create call, then POST an SDP offer with the token (see
  `docs/modules/user/pages/webrtc.adoc`).
