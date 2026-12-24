---
name: wolf-api-endpoint
description: Checklist for adding or changing an endpoint or event in Wolf's Unix-socket control API (src/moonlight-server/api) or event bus. Not for the Moonlight REST server.
---

Work in this order, skipping what does not apply (worked example: commit `ffcd074`).

1. `api/api.hpp`: request/response structs and the `endpoint_<Name>` declaration. reflect-cpp serializes
   them; no hand-written JSON.
2. `api/unix_socket_server.cpp`: `state_->http.add(method, "/api/v1/...", {summary, description,
   request_description, response_description, handler})`. This metadata is the OpenAPI spec.
3. `api/endpoints.cpp`: parse and validate, answer `GenericErrorResponse` on failure, then fire an event
   instead of calling another component.
4. New event: struct in `events/events.hpp`, added to all three type lists there (handlers, `EventBusType`,
   `EventsVariant`). Register the handler where the resource lives (`runners/docker.cpp`, `sessions/`) and
   keep the registration alive as long as the resource. `api/api.cpp` forwards every variant to SSE
   clients, so the event must serialize.
5. New field on a serialized event type: update its `Reflector` in `events/reflectors.hpp` (struct and `from`).
6. Docker features: declare in `src/core/src/core/docker.hpp`, implement under `src/core/src/platforms/all/docker`.
7. `tests/testWolfAPI.cpp`: extend the nearest `[API]` test case.
8. `docs/modules/dev/partials/spec.json` is the body of `GET /api/v1/openapi-schema`, pretty-printed with two
   spaces. No generator exists: temporarily request it in an API test, print it with `std::cout` between
   marker lines, copy it from `.tmp-local/wolf-dev.log`, then remove the request. Never hand-edit it.
9. `bash .claude/scripts/wolf-dev.sh test "[API]"`.
