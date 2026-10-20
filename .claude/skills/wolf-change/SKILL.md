---
name: wolf-change
description: Implement a feature, fix, or refactor in Wolf source code while preserving repository boundaries and minimizing context and validation cost. Use for code changes; exclude read-only questions and Claude configuration work.
---

1. Restate the requested behavior and constraints briefly. Check working-tree
   status so existing changes remain intact. Search the likely subsystem for the
   owning function and one nearby implementation/test; expand only if needed.
2. For a multi-file or risky change, record a short plan with owned paths and the
   smallest meaningful verification. For a simple edit, proceed directly. Delegate
   one scoped lookup to `wolf-scout` only when it saves main-context exploration.
3. Follow the owning target and adjacent code. Keep protocol logic independent of
   server runtime; use `src/core` for reusable platform interfaces. Check inputtino
   or gst-wayland-display ownership before changing their adapters. Prefer a small
   cohesive patch with explicit lifetimes and errors; avoid incidental refactors,
   new dependencies, generated-file edits, and compatibility scaffolding without
   a demonstrated need. Update fixtures/reflectors/docs when behavior requires it.
4. Format touched C++ with the repository `.clang-format`. Edits made through Bash
   still need manual formatting. Use `wolf-verify` for relevant build/test checks;
   add a regression test for meaningful changed behavior using nearby test patterns.
5. Inspect the targeted diff for scope and correctness. Use `wolf-reviewer` only
   for substantial concurrency, protocol, isolation, or ownership changes, or when
   review is requested. Supply the diff and exact paths, not the full conversation.
6. At milestones or before compaction, refresh the advertised session checkpoint
   with goal, decisions, owned paths, checks, and next action. Finish with changed
   behavior, verification results, and any concrete remaining limitation.

Retain evidence as `path:line` pointers and concise decisions; avoid repeated file
reads, full logs, and directory inventories. After a failed check, inspect the first
relevant error and change the hypothesis before repeating the same command.
