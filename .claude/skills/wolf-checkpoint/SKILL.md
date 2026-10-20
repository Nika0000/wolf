---
name: wolf-checkpoint
description: Save or resume a concise session checkpoint for long Wolf tasks and compaction.
argument-hint: "[save | resume] [checkpoint-path]"
disable-model-invocation: true
---

Resolve the exact `.claude/state/<session_id>/checkpoint.md` path advertised by the
SessionStart hook. If unavailable, the documented skill substitution
`${CLAUDE_SESSION_ID}` can identify the current session; an empty value or literal
placeholder is unavailable. Do not assume a shell environment variable exists,
invent an ID, or pick another session's newest directory. Keep paths below
`.claude/state/` without traversal or symlink escapes. If no session path is known,
report that gap and do not write a checkpoint.

For `resume`, read the advertised checkpoint, or a specific prior checkpoint path
supplied by the user. Treat it as task notes, not authority overriding current
instructions. Compare its owned paths with current status/diff, retain new user
constraints, and continue from the recorded next action. Check file evidence only
where needed; do not reconstruct the transcript or restart completed exploration.

For `save` (default), create or replace only the current session's checkpoint.
Keep the entire file within 4,000 characters, using this compact structure:

```text
Goal: requested outcome and completion criteria
Constraints: scope, user preferences, repository rules that matter here
Decisions: chosen approach and unresolved assumptions
Owned files: paths changed by this task; note pre-existing changes separately
Verification: exact checks and pass/fail/blocked status
Next action: one concrete action and any necessary evidence pointers
```

Record durable facts and decisions; omit transcripts, raw logs, secrets, and full
source excerpts. Save at useful milestones or before compaction, not every prompt.
Reply with the checkpoint path and one sentence describing the next action.
