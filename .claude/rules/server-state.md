---
paths:
  - "src/moonlight-server/state/**/*"
  - "src/moonlight-server/sessions/**/*"
  - "src/moonlight-server/events/**/*"
  - "src/moonlight-server/runners/**/*"
  - "src/moonlight-server/control/**/*"
  - "src/moonlight-server/api/**/*"
  - "src/moonlight-server/wolf.cpp"
---

Atom updates must derive from the current snapshot; avoid read-modify-store changes
that can overwrite concurrent updates. Keep external side effects outside update
functions that may be retried. Do not mutate pointees shared across snapshots
without the existing component's explicit ownership/synchronization contract.

Retain event-handler registrations for their intended lifetime and release them
during teardown. Capture owned values across asynchronous boundaries; check that
session removal, runner exit, and shutdown cannot outlive captured resources.

Keep the Unix-socket control API distinct from Moonlight REST. Config/API/event
model changes need matching reflectors and relevant fixtures; preserve defaults
and migration behavior in `state/configTOML.cpp` and `state/default/`.
