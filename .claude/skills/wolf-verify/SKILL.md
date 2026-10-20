---
name: wolf-verify
description: Build, test, or validate Wolf changes using the existing CMake configuration and narrowly selected Catch2 checks. Use when validation is requested or a source change needs verification.
---

Choose checks from changed behavior and affected targets. Documentation/configuration
edits need their own syntax or content checks; do not compile Wolf for those alone.

1. Start with the active build directory (usually `build/`). Inspect its
   `CMakeCache.txt` for compiler, generator, C++ standard, `BUILD_SHARED_LIBS`, and
   relevant `TEST_*`/`LINK_RUST_WAYLAND` options. Reuse the configuration. Do not
   delete caches, fetch dependencies, or switch compiler/generator to run a check.
2. Build only the affected target with `cmake --build <build-dir> --target <target>`.
   Common targets are `wolf` and `wolftests`; Ninja builds also support
   `ninja -C <build-dir> wolf` or `ninja -C <build-dir> wolftests`. Public-header
   changes need their relevant consumers built. CMake/interface changes may justify
   additional configurations from the CI matrix; ordinary edits do not.
3. Run Catch2 from `<build-dir>/tests` so configured assets resolve. Find the
   relevant `TEST_CASE`/tags in source before using `--list-tests`. Start with one
   quoted test name/tag or `-c "section"`; broaden only for changed shared behavior
   or an unresolved failure. Do not rerun a passing check without new evidence.
4. Preserve existing environment. Inspect only needed values for
   `HOST_APPS_STATE_FOLDER`, `GST_PLUGIN_PATH`, `XDG_RUNTIME_DIR`, and `RUST_LOG`;
   do not dump all environment variables. Follow `.github/workflows/linux-build-test.yml`
   or `docs/modules/dev/pages/manual_build.adoc` for missing setup. The Wayland plugin
   must be discoverable when required; paths depend on the installation.
5. Derive hardware gates from actual CMake/cache entries. Current gates include
   `TEST_DOCKER`, `TEST_NVIDIA`, `TEST_VIRTUAL_INPUT`, `TEST_UHID`, `TEST_EXCEPTIONS`,
   and `LINK_RUST_WAYLAND`; inspect other mentioned flags before relying on them.
   Missing Docker, devices, privileges, GPU, or plugins is an environment limitation,
   not a passing test. Do not silently disable relevant tests or change the cache.
6. If no build exists and compilation is necessary, configure C++20 using the
   repository build instructions and available dependencies. Baseline:

   ```sh
   cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=20 -DCATCH_DEVELOPMENT_BUILD=ON
   ```

   Inspect available dependencies/hardware before configuring: FetchContent may need
   network access. Prefer the documented devcontainer when host dependencies are absent.

Capture large command output in a temporary log and retain the exit status. Read the
first relevant diagnostic and a bounded tail on failure. Report exact commands/selectors,
pass/fail, and skipped or blocked checks; never equate a successful build with runtime
verification. Format changed C++ and run `git diff --check` before finishing code edits.
