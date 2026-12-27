---
paths:
  - "src/moonlight-protocol/**/*"
  - "src/moonlight-server/rest/**/*"
  - "src/moonlight-server/rtsp/**/*"
  - "src/moonlight-server/rtp/**/*"
---

Keep the Moonlight protocol library platform-agnostic and independent of server
runtime. Validate packet/string lengths before parsing, indexing, or casting.
Preserve wire sizes, byte order, framing, sequence wraparound, and crypto input
contracts when modifying packet code. Use fixed-width types for wire fields.

Keep parsing/serialization separate from transport and side effects. Extend
existing protocol fixtures/tests with the concrete malformed or boundary case
that motivated a behavior change; avoid implementation-mirroring tests.
