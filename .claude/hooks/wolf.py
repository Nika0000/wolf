#!/usr/bin/env python3
"""Small local Claude hooks: no model calls, shell rewriting, or transcript loading."""

import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[2]
CHECKPOINT_LIMIT = 4000
CPP_SUFFIXES = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx"}
EXCLUDED_PARTS = {"build", "_deps", "vendor", "third_party", "generated", "CMakeFiles"}


def emit_context(event, message):
    print(json.dumps({"hookSpecificOutput": {"hookEventName": event, "additionalContext": message}}))


def state_dir(payload):
    session_id = payload.get("session_id", "")
    if not isinstance(session_id, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,128}", session_id):
        return None
    directory = ROOT / ".claude" / "state" / session_id
    parents = [ROOT / ".claude", ROOT / ".claude" / "state", directory]
    if any(parent.is_symlink() for parent in parents):
        return None
    if not directory.resolve().is_relative_to(ROOT.resolve()):
        return None
    directory.mkdir(parents=True, exist_ok=True)
    return directory


def state_file(directory, name):
    path = directory / name
    return None if path.is_symlink() else path


def read_tail(path, limit):
    if path is None or not path.is_file():
        return ""
    with path.open("rb") as stream:
        stream.seek(0, os.SEEK_END)
        stream.seek(max(0, stream.tell() - limit))
        return stream.read(limit).decode("utf-8", errors="replace")


def recorded_paths(directory):
    paths = set()
    for line in read_tail(state_file(directory, "edits.jsonl"), 65536).splitlines():
        try:
            path = json.loads(line).get("path")
            if (
                isinstance(path, str) and len(path) <= 400
                and not Path(path).is_absolute() and ".." not in Path(path).parts
            ):
                paths.add(path)
        except (ValueError, AttributeError):
            continue
    selected = []
    size = 2
    for path in sorted(paths):
        size += len(json.dumps(path)) + 2
        if size > 1800 or len(selected) == 40:
            break
        selected.append(path)
    return selected


def session_start(payload):
    directory = state_dir(payload)
    if directory is None:
        return
    relative = directory.relative_to(ROOT).as_posix()
    message = f"Wolf checkpoint for this session: {relative}/checkpoint.md (max 4,000 characters)."
    if payload.get("source") in {"resume", "compact"}:
        checkpoint = state_file(directory, "checkpoint.md")
        if checkpoint is not None and checkpoint.is_file():
            with checkpoint.open(encoding="utf-8", errors="replace") as stream:
                content = stream.read(CHECKPOINT_LIMIT)
            message += "\nSaved task checkpoint; reconcile with latest user instructions and current diff:\n" + content
        paths = recorded_paths(directory)
        if paths:
            message += "\nPaths edited through file tools (may also contain earlier user edits): " + json.dumps(paths)
        message += "\nHooks do not record test success or recover unsaved decisions. Verify before claiming completion."
    emit_context("SessionStart", message)


def pre_compact(payload):
    directory = state_dir(payload)
    if directory is None:
        return
    snapshot = state_file(directory, "snapshot.json")
    if snapshot is None:
        return
    data = {"file_tool_edits": recorded_paths(directory), "verification": "Consult checkpoint; not tracked by hooks."}
    # Replace atomically so overlapping hooks never leave a partially written snapshot.
    with tempfile.NamedTemporaryFile(mode="w", dir=directory, delete=False, encoding="utf-8") as stream:
        temporary = Path(stream.name)
        json.dump(data, stream)
        stream.write("\n")
    try:
        temporary.replace(snapshot)
    finally:
        temporary.unlink(missing_ok=True)


def edited_file(payload):
    raw = payload.get("tool_input", {}).get("file_path")
    if not isinstance(raw, str) or not raw:
        return None
    path = Path(raw)
    if not path.is_absolute():
        path = Path(payload.get("cwd") or ROOT) / path
    path = path.resolve()
    if not path.is_relative_to(ROOT.resolve()) or not path.is_file():
        return None
    relative = path.relative_to(ROOT.resolve())
    if set(relative.parts) & EXCLUDED_PARTS or any(part.startswith("cmake-build-") for part in relative.parts):
        return None
    return path


def format_edit(payload):
    if payload.get("tool_name") not in {"Edit", "Write"}:
        return
    path = edited_file(payload)
    if path is None:
        return
    directory = state_dir(payload)
    if directory is not None and not path.is_relative_to(ROOT / ".claude" / "state"):
        journal = state_file(directory, "edits.jsonl")
        if journal is not None:
            entry = json.dumps({"path": path.relative_to(ROOT).as_posix()}) + "\n"
            with journal.open("a", encoding="utf-8") as stream:
                stream.write(entry)
    relative = path.relative_to(ROOT)
    if relative.parts[0] not in {"src", "tests"} or path.suffix not in CPP_SUFFIXES:
        return
    formatter = shutil.which("clang-format-18") or shutil.which("clang-format")
    if formatter is None:
        # One short notice per session, not one model-context warning per edit.
        marker = state_file(directory, "formatter-missing") if directory is not None else None
        if marker is not None:
            try:
                with marker.open("x"):
                    pass
            except FileExistsError:
                return
        emit_context(
            "PostToolUse",
            "clang-format is unavailable; install clang-format 18 and format edited C/C++ files before completion.",
        )
        return
    try:
        result = subprocess.run(
            [formatter, "--style=file", "-i", str(path)], cwd=ROOT,
            capture_output=True, text=True, timeout=10, check=False,
        )
    except (OSError, subprocess.TimeoutExpired):
        emit_context(
            "PostToolUse",
            f"Formatting did not complete for {relative}; run clang-format manually before completion.",
        )
        return
    if result.returncode:
        detail = (result.stderr or result.stdout or "formatter returned an error")[:800]
        emit_context("PostToolUse", f"Formatting failed for {relative}: {detail}")


def graphify_guard(payload):
    if (
        os.environ.get("WOLF_CLAUDE_GRAPHIFY", "1") == "0"
        or not (ROOT / "graphify-out" / "graph.json").is_file()
    ):
        return
    executable = shutil.which("graphify")
    if executable is None:
        return
    mode = {"Bash": "search", "Grep": "search", "Read": "read", "Glob": "read"}.get(payload.get("tool_name"))
    if mode is None:
        return
    try:
        result = subprocess.run(
            [executable, "hook-guard", mode], input=json.dumps(payload), cwd=ROOT,
            capture_output=True, text=True, timeout=3, check=False,
        )
    except (OSError, subprocess.TimeoutExpired):
        return
    # Optional navigation hints must never block editing or overwhelm main context.
    if result.returncode != 0 or not result.stdout or len(result.stdout) > 8000:
        return
    try:
        response = json.loads(result.stdout)
    except ValueError:
        hint = result.stdout.strip()
    else:
        specific = response.get("hookSpecificOutput", {}) if isinstance(response, dict) else {}
        hint = specific.get("additionalContext") if isinstance(specific, dict) else None
    if isinstance(hint, str) and hint:
        emit_context("PreToolUse", hint[:1000])


def handle(payload):
    handlers = {"SessionStart": session_start, "PreCompact": pre_compact, "PostToolUse": format_edit}
    handler = handlers.get(payload.get("hook_event_name"))
    if handler is not None:
        handler(payload)


def main():
    try:
        payload = json.load(sys.stdin)
        if not isinstance(payload, dict):
            return
        if sys.argv[1:] == ["graphify"]:
            graphify_guard(payload)
        else:
            handle(payload)
    except (OSError, ValueError, TypeError, AttributeError):
        # Local assistance is best effort; a broken/missing tool must not block work.
        return


if __name__ == "__main__":
    main()
