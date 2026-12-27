#!/usr/bin/env python3
"""PostToolUse hook: format edited C/C++ under src/ with the clang-format version CI uses."""

import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SUFFIXES = {".c", ".cpp", ".h", ".hpp"}  # the extensions CI formats


def main():
    try:
        path = Path(json.load(sys.stdin)["tool_input"]["file_path"]).resolve()
        relative = path.relative_to(ROOT)
    except (ValueError, KeyError, TypeError):
        return
    if relative.parts[0] != "src" or path.suffix not in SUFFIXES or not path.is_file():
        return
    try:
        result = subprocess.run(
            ["uvx", "clang-format@18.1.8", "--style=file", "-i", str(path)],
            cwd=ROOT, capture_output=True, text=True, timeout=50,
        )
        error = result.stderr[-500:] if result.returncode else ""
    except (OSError, subprocess.TimeoutExpired) as exc:
        error = str(exc)
    if error:
        message = f"clang-format 18 did not run on {relative.as_posix()}: {error}"
        print(json.dumps({"hookSpecificOutput": {"hookEventName": "PostToolUse", "additionalContext": message}}))


if __name__ == "__main__":
    main()
