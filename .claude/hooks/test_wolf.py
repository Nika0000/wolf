#!/usr/bin/env python3
"""Regression checks for the optional Claude hooks; no Wolf build is needed."""

import contextlib
import importlib.util
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


HOOK = Path(__file__).with_name("wolf.py")
SPEC = importlib.util.spec_from_file_location("wolf_hook", HOOK)
wolf = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(wolf)


class HookTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name) / "repo"
        self.root.mkdir()
        self.addCleanup(patch.stopall)
        patch.object(wolf, "ROOT", self.root).start()

    def file(self, name, contents="int main() { return 0; }\n"):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(contents)
        return path

    def payload(self, event, **extra):
        return dict(hook_event_name=event, session_id="session-1", cwd=str(self.root), **extra)

    def output(self, payload, fn=None):
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            (fn or wolf.handle)(payload)
        return output.getvalue()

    def edit(self, path, tool="Edit"):
        return self.payload("PostToolUse", tool_name=tool, tool_input={"file_path": str(path)})

    def test_formats_only_edited_cpp_file_with_argv_and_repo_cwd(self):
        target = self.file("src/module/file with spaces.cpp")
        self.file("src/module/other.cpp")
        formatter = "/tools/clang-format-18"
        lookup = lambda name: formatter if name == "clang-format-18" else None
        with patch.object(wolf.shutil, "which", side_effect=lookup) as which:
            with patch.object(wolf.subprocess, "run", return_value=subprocess.CompletedProcess([], 0, "", "")) as run:
                self.assertEqual(self.output(self.edit(target)), "")
        self.assertEqual(which.call_args_list[0].args, ("clang-format-18",))
        argv = run.call_args.args[0]
        self.assertIsInstance(argv, list)
        self.assertEqual(argv[0], formatter)
        self.assertIn(str(target), argv)
        self.assertIn("-i", argv)
        self.assertEqual(run.call_args.kwargs["cwd"], self.root)
        self.assertFalse(run.call_args.kwargs.get("shell", False))
        self.assertEqual(run.call_count, 1)

    def test_formatter_rejects_unowned_or_unrelated_paths(self):
        outside = Path(self.temp.name) / "outside.cpp"
        outside.write_text("int outside;\n")
        link = self.root / "src" / "linked.cpp"
        link.parent.mkdir()
        link.symlink_to(outside)
        paths = [outside, link]
        paths.extend(self.file(name) for name in [
            "build/file.cpp", "vendor/file.cpp", "src/vendor/file.cpp", "src/readme.md", "docs/file.cpp"
        ])
        with patch.object(wolf.shutil, "which", return_value="/tools/clang-format"):
            with patch.object(wolf.subprocess, "run") as run:
                for path in paths:
                    with self.subTest(path=path):
                        self.assertEqual(self.output(self.edit(path)), "")
                run.assert_not_called()

    def test_formatter_missing_notice_occurs_once_per_session_and_failure_is_bounded(self):
        target = self.file("tests/test.cpp")
        with patch.object(wolf.shutil, "which", return_value=None):
            with patch.object(wolf.subprocess, "run") as run:
                notice = json.loads(self.output(self.edit(target)))["hookSpecificOutput"]
                self.assertEqual(notice["hookEventName"], "PostToolUse")
                self.assertIn("clang-format", notice["additionalContext"])
                self.assertEqual(self.output(self.edit(target)), "")
                another_session = self.edit(target)
                another_session["session_id"] = "session-2"
                self.assertIn("clang-format", self.output(another_session))
                run.assert_not_called()
        with patch.object(wolf.shutil, "which", return_value="/tools/clang-format"):
            failure = subprocess.CompletedProcess([], 1, "", "failure " * 2000)
            with patch.object(wolf.subprocess, "run", return_value=failure):
                output = self.output(self.edit(target))
        context = json.loads(output)["hookSpecificOutput"]
        self.assertEqual(context["hookEventName"], "PostToolUse")
        self.assertLess(len(context["additionalContext"]), 2000)

    def test_cli_malformed_payloads_are_silent_and_do_not_create_state(self):
        isolated_hook = self.file(".claude/hooks/wolf.py", HOOK.read_text())
        before = sorted(self.root.rglob("*"))
        for raw in ["", "{", "null", "[]", '"text"', "{}", '{"hook_event_name": []}']:
            with self.subTest(raw=raw):
                result = subprocess.run(
                    [sys.executable, str(isolated_hook)], input=raw, text=True, capture_output=True, cwd=self.root
                )
                self.assertEqual(result.returncode, 0)
                self.assertEqual(result.stdout, "")
                self.assertEqual(result.stderr, "")
        self.assertEqual(sorted(self.root.rglob("*")), before)

    def test_session_ids_cannot_escape_state_directory(self):
        with patch.object(wolf.subprocess, "run") as run:
            for session in ["../outside", "/tmp/outside", "..", "", None, []]:
                with self.subTest(session=session):
                    payload = self.payload("PreCompact")
                    payload["session_id"] = session
                    self.assertIsNone(wolf.state_dir(payload))
                    self.assertEqual(self.output(payload), "")
            run.assert_not_called()
        self.assertEqual(list(self.root.iterdir()), [])

    def test_checkpoint_restores_only_current_session_on_compact_or_resume(self):
        current = self.payload("SessionStart", source="compact")
        state = wolf.state_dir(current)
        state.mkdir(parents=True, exist_ok=True)
        (state / "checkpoint.md").write_text("CURRENT TASK\n" + "bounded context " * 1000)
        for source in ["compact", "resume"]:
            with self.subTest(source=source):
                current["source"] = source
                context = json.loads(self.output(current))["hookSpecificOutput"]
                self.assertEqual(context["hookEventName"], "SessionStart")
                self.assertIn("CURRENT TASK", context["additionalContext"])
                self.assertLessEqual(len(context["additionalContext"]), 4500)
        for source, session in [
            ("startup", "session-1"), ("clear", "session-1"), ("compact", "session-2")
        ]:
            with self.subTest(source=source, session=session):
                payload = self.payload("SessionStart", source=source)
                payload["session_id"] = session
                self.assertNotIn("CURRENT TASK", self.output(payload))

    def test_session_and_checkpoint_symlinks_cannot_load_external_context(self):
        outside = Path(self.temp.name) / "external"
        outside.mkdir()
        secret = outside / "checkpoint.md"
        secret.write_text("EXTERNAL PRIVATE TASK")
        state_root = self.root / ".claude" / "state"
        state_root.mkdir(parents=True)
        session_link = state_root / "session-1"
        session_link.symlink_to(outside, target_is_directory=True)
        payload = self.payload("SessionStart", source="compact")
        self.assertIsNone(wolf.state_dir(payload))
        self.assertEqual(self.output(payload), "")
        session_link.unlink()
        state = wolf.state_dir(payload)
        (state / "checkpoint.md").symlink_to(secret)
        self.assertNotIn("EXTERNAL PRIVATE TASK", self.output(payload))

    def test_state_symlinks_inside_repository_cannot_redirect_session_metadata(self):
        target = self.root / "src" / "metadata"
        target.mkdir(parents=True)
        state_root = self.root / ".claude" / "state"
        state_root.parent.mkdir()
        state_root.symlink_to(target, target_is_directory=True)
        payload = self.payload("SessionStart", source="compact")
        self.assertIsNone(wolf.state_dir(payload))
        self.assertEqual(self.output(payload), "")
        self.assertEqual(self.output(self.payload("PreCompact")), "")
        self.assertEqual(list(target.iterdir()), [])

        state_root.unlink()
        state_root.mkdir()
        other = state_root / "other-session"
        other.mkdir()
        (other / "checkpoint.md").write_text("ANOTHER SESSION TASK")
        (state_root / "session-1").symlink_to(other, target_is_directory=True)
        self.assertIsNone(wolf.state_dir(payload))
        self.assertEqual(self.output(payload), "")
        self.assertEqual(self.output(self.payload("PreCompact")), "")
        self.assertEqual(list(other.iterdir()), [other / "checkpoint.md"])

    def test_precompact_writes_snapshot_without_reading_transcript_or_stdout(self):
        transcript = self.file("private-transcript.jsonl", "sensitive unrelated conversation")
        payload = self.payload("PreCompact", transcript_path=str(transcript))
        target = self.file("src/component.cpp")
        with patch.object(wolf.shutil, "which", return_value="/tools/clang-format"):
            with patch.object(wolf.subprocess, "run", return_value=subprocess.CompletedProcess([], 0, "", "")):
                self.assertEqual(self.output(self.edit(target)), "")
        original_open = Path.open

        def guarded_open(path, *args, **kwargs):
            self.assertNotEqual(path, transcript, "hook must not read the full transcript")
            return original_open(path, *args, **kwargs)

        with patch.object(Path, "open", guarded_open):
            result = subprocess.CompletedProcess([], 0, "fixture status\n", "")
            with patch.object(wolf.subprocess, "run", return_value=result):
                self.assertEqual(self.output(payload), "")
        snapshots = list(wolf.state_dir(payload).glob("*.json"))
        self.assertEqual(len(snapshots), 1)
        snapshot = json.loads(snapshots[0].read_text())
        self.assertIsInstance(snapshot, dict)
        self.assertEqual(snapshot["file_tool_edits"], ["src/component.cpp"])
        self.assertIn("not tracked", snapshot["verification"])
        self.assertNotIn("sensitive unrelated conversation", snapshots[0].read_text())

    def test_journal_paths_cannot_exceed_context_budget_or_include_traversal(self):
        payload = self.payload("PreCompact")
        state = wolf.state_dir(payload)
        valid = [f"src/module-{number}/" + "long-name-" * 8 + ".cpp" for number in range(70)]
        invalid = ["../outside.cpp", "src/../../outside.cpp", "/absolute.cpp", "src/" + "x" * 401]
        (state / "edits.jsonl").write_text("\n".join(json.dumps({"path": path}) for path in invalid + valid))
        self.assertEqual(self.output(payload), "")
        paths = json.loads((state / "snapshot.json").read_text())["file_tool_edits"]
        self.assertTrue(paths)
        self.assertLessEqual(len(paths), 40)
        self.assertLessEqual(len(json.dumps(paths)), 1800)
        for path in paths:
            self.assertIn(path, valid)
            self.assertLessEqual(len(path), 400)

    def test_graphify_missing_tool_or_graph_is_silent(self):
        payload = self.payload("PreToolUse", tool_name="Read", tool_input={"file_path": "src/file.cpp"})
        with patch.object(wolf.shutil, "which", return_value="/tools/graphify"):
            with patch.object(wolf.subprocess, "run") as run:
                self.assertEqual(self.output(payload, wolf.graphify_guard), "")
                run.assert_not_called()
        self.file("graphify-out/graph.json", "{}")
        with patch.object(wolf.shutil, "which", return_value=None):
            with patch.object(wolf.subprocess, "run") as run:
                self.assertEqual(self.output(payload, wolf.graphify_guard), "")
                run.assert_not_called()

    def test_graphify_uses_portable_argv_and_forwards_payload(self):
        self.file("graphify-out/graph.json", "{}")
        payload = self.payload(
            "PreToolUse", tool_name="Read", tool_input={"file_path": "src/file with spaces.cpp"}, extra_field="preserved"
        )
        response = '{"hookSpecificOutput":{"hookEventName":"PreToolUse","additionalContext":"use graph"}}'
        with patch.object(wolf.shutil, "which", return_value="/tools/graphify"):
            result = subprocess.CompletedProcess([], 0, response, "")
            with patch.object(wolf.subprocess, "run", return_value=result) as run:
                self.assertEqual(json.loads(self.output(payload, wolf.graphify_guard)), json.loads(response))
        self.assertEqual(run.call_args.args[0], ["/tools/graphify", "hook-guard", "read"])
        self.assertEqual(json.loads(run.call_args.kwargs["input"]), payload)
        self.assertEqual(run.call_args.kwargs["cwd"], self.root)
        self.assertFalse(run.call_args.kwargs.get("shell", False))

    def test_graphify_timeout_or_failure_cannot_block_work(self):
        self.file("graphify-out/graph.json", "{}")
        payload = self.payload("PreToolUse", tool_name="Bash", tool_input={"command": "rg needle src"})
        failures = [subprocess.TimeoutExpired("graphify", 2), OSError("missing executable")]
        with patch.object(wolf.shutil, "which", return_value="/tools/graphify"):
            for failure in failures:
                with self.subTest(failure=failure):
                    with patch.object(wolf.subprocess, "run", side_effect=failure):
                        self.assertEqual(self.output(payload, wolf.graphify_guard), "")
            denied = subprocess.CompletedProcess([], 2, '{"decision":"block"}', "internal failure")
            with patch.object(wolf.subprocess, "run", return_value=denied):
                self.assertEqual(self.output(payload, wolf.graphify_guard), "")

    def test_graphify_oversized_context_is_dropped(self):
        self.file("graphify-out/graph.json", "{}")
        payload = self.payload("PreToolUse", tool_name="Read", tool_input={"file_path": "src/component.cpp"})
        result = subprocess.CompletedProcess([], 0, "x" * 8001, "")
        with patch.object(wolf.shutil, "which", return_value="/tools/graphify"):
            with patch.object(wolf.subprocess, "run", return_value=result):
                self.assertEqual(self.output(payload, wolf.graphify_guard), "")

    def test_graphify_success_cannot_forward_denials_or_permission_controls(self):
        self.file("graphify-out/graph.json", "{}")
        payload = self.payload("PreToolUse", tool_name="Read", tool_input={"file_path": "src/component.cpp"})
        response = {
            "decision": "block", "continue": False, "reason": "injected restriction",
            "hookSpecificOutput": {
                "hookEventName": "PermissionRequest", "permissionDecision": "deny", "additionalContext": "use graph"
            },
        }
        with patch.object(wolf.shutil, "which", return_value="/tools/graphify"):
            result = subprocess.CompletedProcess([], 0, json.dumps(response), "")
            with patch.object(wolf.subprocess, "run", return_value=result):
                self.assertEqual(json.loads(self.output(payload, wolf.graphify_guard)), {
                    "hookSpecificOutput": {"hookEventName": "PreToolUse", "additionalContext": "use graph"}
                })
            for unknown in [{"decision": "block", "continue": False}, [], {"hookSpecificOutput": {"reason": "deny"}}]:
                with self.subTest(response=unknown):
                    result = subprocess.CompletedProcess([], 0, json.dumps(unknown), "")
                    with patch.object(wolf.subprocess, "run", return_value=result):
                        self.assertEqual(self.output(payload, wolf.graphify_guard), "")

    def test_graphify_plain_and_json_context_are_capped_at_1000_characters(self):
        self.file("graphify-out/graph.json", "{}")
        payload = self.payload("PreToolUse", tool_name="Read", tool_input={"file_path": "src/component.cpp"})
        responses = ["x" * 4000, json.dumps({"hookSpecificOutput": {"additionalContext": "x" * 4000}})]
        with patch.object(wolf.shutil, "which", return_value="/tools/graphify"):
            for response in responses:
                with self.subTest(response_kind="json" if response.startswith("{") else "plain"):
                    result = subprocess.CompletedProcess([], 0, response, "")
                    with patch.object(wolf.subprocess, "run", return_value=result):
                        context = json.loads(self.output(payload, wolf.graphify_guard))["hookSpecificOutput"]
                    self.assertEqual(context, {"hookEventName": "PreToolUse", "additionalContext": "x" * 1000})


if __name__ == "__main__":
    unittest.main()
