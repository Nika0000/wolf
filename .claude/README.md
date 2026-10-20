# Claude Code for Wolf

Start Claude Code in the repository root. Project defaults use Sonnet with medium
effort; the read-only scout uses Haiku and substantive review uses Sonnet. Change
the session model with `/model` and raise effort with `/effort high` when a difficult
concurrency/protocol change warrants it. Existing local settings can override
project defaults; they remain untouched and are ignored by Git.
[Model configuration](https://code.claude.com/docs/en/model-config)

## Available workflows

| Command / agent | Use |
| --- | --- |
| `/wolf-change <task>` | Implement a scoped feature/fix following Wolf's layers and style. |
| `/wolf-verify` | Select relevant build targets/Catch2 checks and preserve the current environment. |
| `/wolf-checkpoint` | Save goal, constraints, decisions, owned files, checks, and next action. |
| `/wolf-checkpoint resume <path>` | Explicitly resume notes from a previous session. |
| `wolf-scout` | One bounded read-only lookup; Haiku, at most 10 turns and 250 words returned. |
| `wolf-reviewer` | Supplied targeted diff plus paths; Sonnet, at most 12 turns and three findings. |

Change/verification skills can load when relevant. Checkpoint is a manual workflow;
the working contract also tells Claude to maintain its checkpoint directly during
long tasks. Agents have only Read/Grep/Glob, so the main agent provides the reviewer
with a targeted diff. Neither agent can edit files or run shell commands.
[Skills](https://code.claude.com/docs/en/skills),
[subagents](https://code.claude.com/docs/en/sub-agents)

`CLAUDE.md` holds the short always-loaded contract. Five rules in `rules/` load only
for matching paths: platform boundaries, server state, GStreamer ownership,
protocol correctness, and tests/builds. Detailed architecture stays in `AGENTS.md`
and existing developer docs, read as needed.
[Project memory and scoped rules](https://code.claude.com/docs/en/memory)

## Local hooks

Requirements: Python 3.9+ and current Claude Code supporting exec-form hook `args`.
Configuration/frontmatter validation was performed with Claude Code 2.1.296.

| Event | Behavior |
| --- | --- |
| SessionStart | Advertise this session's checkpoint path; on compact/resume inject at most 4,000 checkpoint characters and a bounded edited-path list. |
| PostToolUse: Edit/Write | Record the edited path and format only that eligible `src/` or `tests/` C/C++ file. Successful formatting is silent. |
| PreCompact | Save a small atomic snapshot of file-tool edits; never load a transcript or call a model. |
| PreToolUse: Bash/Grep/Read/Glob | Preserve optional Graphify navigation hints when its executable and graph exist. Failure/missing tools leave normal work available. |

The formatter prefers `clang-format-18`, then `clang-format`, using the repository
`.clang-format`. Install version 18 to match CI. If absent, one notice per session
asks for manual formatting; the hook cannot verify style without a formatter.
Bash-based file changes require manual formatting. Generated/vendor/build paths
and files resolving outside the repository are excluded.

Hooks are local command processes with no model/API calls. They do not rewrite
shell commands, run builds on every edit, grant tool permissions, or filter away
test failures. Graphify hints use PATH discovery, have a three-second timeout,
and can be disabled with `WOLF_CLAUDE_GRAPHIFY=0`. RTK is optional and invoked
explicitly when a command summary is useful.
[Hook reference](https://code.claude.com/docs/en/hooks)

Session files live in ignored `.claude/state/<session-id>/`:
`checkpoint.md` contains task notes; `edits.jsonl` records file-tool paths;
`snapshot.json` is the compact-time snapshot. Sessions are isolated by ID.
Hooks capture file paths, not intent, decisions, or test success; durable task
continuity depends on maintaining the checkpoint. On a new session, old notes are
only used when you explicitly select them with `/wolf-checkpoint resume <path>`.
Do not store secrets or raw transcripts there.

## Cost discipline and validation

Token use is reduced by scoped searches, small always-loaded instructions, on-demand
rules/skills, bounded agent results, and silent hooks. Subagents still consume usage;
delegation is worthwhile only when it avoids substantial main-context work. Actual
savings depend on the task; this setup does not claim a fixed percentage.
[Cost guidance](https://code.claude.com/docs/en/costs)

Run the configuration checks without model calls or a Wolf build:

```sh
python3 -m json.tool .claude/settings.json >/dev/null
claude plugin validate .claude/agents
claude plugin validate .claude/skills
python3 -m unittest discover -s .claude/hooks -p 'test_*.py' -v
git diff --check
```

Tests use temporary repositories and mocked tools; they do not format Wolf source.
Restart Claude Code after configuration changes so the settings and hooks reload.
