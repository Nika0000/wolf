---
paths:
  - "tests/**/*"
  - "**/CMakeLists.txt"
  - "cmake/**/*"
  - ".github/workflows/linux-build-test.yml"
---

Follow adjacent Catch2 cases/tags and configured fixture paths. Tests run from
`<build-dir>/tests`; keep runtime environment and hardware dependencies explicit.
Write focused behavior tests for meaningful regressions, not formatting changes.

Read actual CMake definitions before adding or using gates: Wayland test inclusion
currently uses `LINK_RUST_WAYLAND`. Preserve existing cache choices and support for
g++/clang and shared/static builds. Add sources to the owning target rather than
creating overlapping targets. Keep dependency versions/pins unchanged unless
the task requires an update. Use `wolf-verify` for the narrow validation procedure.
