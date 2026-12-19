#!/usr/bin/env python3
# Copyright 2026 The Pigweed Authors
#
# Licensed under the Apache License, Version 2.0 (the "License"); you may not
# use this file except in compliance with the License. You may obtain a copy of
# the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
# WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
# License for the specific language governing permissions and limitations under
# the License.
"""Unit tests for `pw_review.cli`."""

from __future__ import annotations

from collections.abc import Sequence
import contextlib
import io
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import textwrap
from typing import Any
import unittest
from unittest import mock

from pw_review import diff, errors, findings, plan, report, run, suite
from pw_review.cli import (
    git as cli_git,
    main as cli,
    parser as cli_parser,
    render as cli_render,
)


def _write_minimal_suite(
    path: Path, suite_id: str, *, scope: str = "**/*.cc"
) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(
        textwrap.dedent(
            f"""\
            schema_version: 1
            suite_id: {suite_id}
            title: {suite_id} Suite
            scope:
              - '{scope}'
            sections:
              - title: Checks
                rules:
                  - id: check-item
                    title: Verify invariant for {suite_id}
                    guidance: Confirm invariant holds in matched files.
            """
        ),
        encoding="utf-8",
    )


class CliTest(unittest.TestCase):
    """Tests for `pw_review.cli` subcommands and error formatting."""

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp_dir = Path(tmp.name)
        env_patch = mock.patch.dict(os.environ, {"PW_REVIEW_AI": "0"})
        env_patch.start()
        self.addCleanup(env_patch.stop)

    def _run_cli_text(
        self, argv: str | list[str], *, stdin_text: str | None = None
    ) -> str:
        argv_list = argv.split() if isinstance(argv, str) else argv
        buf = io.StringIO()
        stdin_ctx = (
            mock.patch.object(sys, "stdin", io.StringIO(stdin_text))
            if stdin_text is not None
            else contextlib.nullcontext()
        )
        with stdin_ctx, contextlib.redirect_stdout(buf):
            rc = cli.main(argv_list)
        self.assertEqual(rc, 0)
        return buf.getvalue()

    def _run_cli_with_stderr(self, argv: str | list[str]) -> tuple[str, str]:
        argv_list = argv.split() if isinstance(argv, str) else argv
        out_buf = io.StringIO()
        err_buf = io.StringIO()
        with (
            contextlib.redirect_stdout(out_buf),
            contextlib.redirect_stderr(err_buf),
        ):
            rc = cli.main(argv_list)
        self.assertEqual(rc, 0)
        return out_buf.getvalue(), err_buf.getvalue()

    def _run_cli_error(
        self, argv: str | list[str], *, stdin_text: str | None = None
    ) -> str:
        argv_list = argv.split() if isinstance(argv, str) else argv
        err_buf = io.StringIO()
        stdin_ctx = (
            mock.patch.object(sys, "stdin", io.StringIO(stdin_text))
            if stdin_text is not None
            else contextlib.nullcontext()
        )
        with stdin_ctx, contextlib.redirect_stderr(err_buf):
            rc = cli.main(argv_list)
        self.assertEqual(rc, 1)
        return err_buf.getvalue()

    def test_resolve_mode_precedence(self) -> None:
        """Verifies `--agent`, `PW_REVIEW_AI`, and harness env precedence."""
        with mock.patch.dict(os.environ, {}, clear=True):
            self.assertEqual(
                cli_render.resolve_mode(False), cli_render.Mode.HUMAN
            )
            self.assertEqual(
                cli_render.resolve_mode(True), cli_render.Mode.AGENT
            )
        with mock.patch.dict(os.environ, {"GEMINI_CLI": "1"}, clear=True):
            self.assertEqual(
                cli_render.resolve_mode(False), cli_render.Mode.AGENT
            )
        with mock.patch.dict(
            os.environ,
            {"GEMINI_CLI": "1", "PW_REVIEW_AI": "0"},
            clear=True,
        ):
            self.assertEqual(
                cli_render.resolve_mode(False), cli_render.Mode.HUMAN
            )
            self.assertEqual(
                cli_render.resolve_mode(True), cli_render.Mode.AGENT
            )
        with mock.patch.dict(os.environ, {"PW_REVIEW_AI": "true"}, clear=True):
            self.assertEqual(
                cli_render.resolve_mode(False), cli_render.Mode.AGENT
            )

    def test_cli_plan_and_lint(self) -> None:
        """Verifies CLI `plan` / `lint` output and strict run-dir reuse."""
        suite_path = self.tmp_dir / "pw_review/suites/pw_cpp_core.yaml"
        _write_minimal_suite(suite_path, "pw-cpp-core")
        extra_suite_path = self.tmp_dir / "pw_review/suites/pw_kvs.yaml"
        _write_minimal_suite(extra_suite_path, "pw-kvs")

        patch_text = textwrap.dedent(
            """\
            diff --git a/pw_kvs/flash.cc b/pw_kvs/flash.cc
            --- a/pw_kvs/flash.cc
            +++ b/pw_kvs/flash.cc
            @@ -1,1 +1,2 @@
             int x = 0;
            +int y = 1;
            """
        )
        patch_path = self.tmp_dir / "change.patch"
        patch_path.write_text(patch_text, encoding="utf-8")
        msg_path = self.tmp_dir / "msg.txt"
        msg_path.write_text("pw_kvs: Update flash\n", encoding="utf-8")
        out_dir = self.tmp_dir / "out"

        cli_git.find_repo_root.cache_clear()
        self.addCleanup(cli_git.find_repo_root.cache_clear)
        with mock.patch.object(
            subprocess,
            "run",
            autospec=True,
            return_value=subprocess.CompletedProcess(
                ["git", "rev-parse", "--show-toplevel"],
                0,
                stdout=f"{self.tmp_dir}\n",
                stderr="",
            ),
        ) as mock_git:
            lint_text = self._run_cli_text(
                ["lint", str(suite_path), str(extra_suite_path)]
            )
            self.assertEqual(
                lint_text.strip(), "Validated 2 suite(s) (2 rule(s))"
            )
            lint_all_text = self._run_cli_text(
                ["lint", "--all", str(suite_path), str(extra_suite_path)]
            )
            self.assertIn("pw-cpp-core, pw-kvs", lint_all_text)
            lint_agent = self._run_cli_text(
                ["lint", "--agent", str(suite_path), str(extra_suite_path)]
            )
            self.assertIn("command: lint\nsuites: 2\nrules: 2\n", lint_agent)
            plan_agent = self._run_cli_text(
                f"plan --agent --patch-file {patch_path} "
                f"--commit-message-file {msg_path} --out-dir {out_dir}"
            )
            mock_git.assert_called_once()

        self.assertIn("command: plan\n", plan_agent)
        self.assertIn("prompts: 2\n", plan_agent)
        self.assertIn("uncovered_files: none\n", plan_agent)
        review_plan = run.RunDir(out_dir).load_manifest().plan
        self.assertEqual(review_plan.repo_root, self.tmp_dir)
        self.assertEqual(
            [p.prompt_id for p in review_plan.prompts],
            ["pw-cpp-core", "pw-kvs"],
        )

        # Verify auto-created `--out-dir` with real `--patch-file`.
        auto_plan_agent = self._run_cli_text(
            f"plan --agent --repo-root {self.tmp_dir} "
            f"--patch-file {patch_path}"
        )
        out_dir_lines = [
            line.removeprefix("out_dir: ")
            for line in auto_plan_agent.splitlines()
            if line.startswith("out_dir: ")
        ]
        self.assertEqual(len(out_dir_lines), 1)
        self.addCleanup(shutil.rmtree, out_dir_lines[0], ignore_errors=True)
        self.assertIn("prompts: 2\n", auto_plan_agent)

        # Re-running `plan` into an existing `--out-dir` refuses to overwrite.
        reuse_err = self._run_cli_error(
            f"plan --repo-root {self.tmp_dir} --patch-file {patch_path} "
            f"--out-dir {out_dir}"
        )
        self.assertIn("code: manifest_already_exists", reuse_err)

        # Planning into a fresh directory preserves unrelated user files.
        shared_dir = self.tmp_dir / "shared_dir"
        shared_dir.mkdir()
        user_patch = shared_dir / "unrelated.patch"
        user_patch.write_text("keep me\n", encoding="utf-8")
        plan_text = self._run_cli_text(
            f"plan --repo-root {self.tmp_dir} --patch-file {patch_path} "
            f"--out-dir {shared_dir}"
        )
        self.assertIn("Planned 2 review prompt(s)", plan_text)
        self.assertIn(
            f"Next: evaluate prompts and run `{plan.DEFAULT_REVIEW_INVOCATION}",
            plan_text,
        )
        self.assertTrue(user_patch.is_file())

    def test_cli_plan_cleans_up_auto_temp_dir_on_failure(self) -> None:
        """Verifies cmd_plan removes an auto-created temp dir on failure."""
        suite_path = self.tmp_dir / "pw_review/suites/pw_cpp_core.yaml"
        _write_minimal_suite(suite_path, "pw-cpp-core")
        patch_path = self.tmp_dir / "change.patch"
        patch_path.write_text(
            "diff --git a/pw_kvs/flash.cc b/pw_kvs/flash.cc\n"
            "--- a/pw_kvs/flash.cc\n+++ b/pw_kvs/flash.cc\n"
            "@@ -1,1 +1,2 @@\n int x = 0;\n+int y = 1;\n",
            encoding="utf-8",
        )
        created_dirs: list[Path] = []
        real_mkdtemp = tempfile.mkdtemp

        def _track_mkdtemp(*args: Any, **kwargs: Any) -> str:
            path_str = real_mkdtemp(*args, **kwargs)
            created_dirs.append(Path(path_str))
            return path_str

        with (
            mock.patch.object(
                tempfile, "mkdtemp", autospec=True, side_effect=_track_mkdtemp
            ),
            mock.patch.object(
                run.RunDir,
                "create",
                autospec=True,
                side_effect=OSError("disk full"),
            ),
        ):
            err_msg = self._run_cli_error(
                f"plan --repo-root {self.tmp_dir} --patch-file {patch_path}"
            )
        self.assertIn("code: io_error", err_msg)
        self.assertEqual(len(created_dirs), 1)
        self.assertFalse(created_dirs[0].exists())

        with (
            mock.patch.object(
                tempfile, "mkdtemp", autospec=True, side_effect=_track_mkdtemp
            ),
            mock.patch.object(
                run.RunDir,
                "create",
                autospec=True,
                side_effect=KeyboardInterrupt(),
            ),
        ):
            with self.assertRaises(KeyboardInterrupt):
                cli.main(
                    [
                        "plan",
                        "--repo-root",
                        str(self.tmp_dir),
                        "--patch-file",
                        str(patch_path),
                    ]
                )
        self.assertEqual(len(created_dirs), 2)
        self.assertFalse(created_dirs[1].exists())

    def test_cli_plan_git_native_diff_and_warnings(self) -> None:
        """Verifies git-native `plan` fallback, dirty tree, and warnings."""
        git_repo = self.tmp_dir / "repo"
        git_repo.mkdir()
        _write_minimal_suite(
            git_repo / "pw_review/suites/pw_cpp_core.yaml",
            "pw-cpp-core",
        )
        committed_diff = (
            "diff --git a/pw_kvs/flash.cc b/pw_kvs/flash.cc\n"
            "--- a/pw_kvs/flash.cc\n+++ b/pw_kvs/flash.cc\n"
            "@@ -1 +1 @@\n-int x = 0;\n+int x = 1;\n"
        )
        dirty_diff = (
            "diff --git a/pw_kvs/flash.cc b/pw_kvs/flash.cc\n"
            "--- a/pw_kvs/flash.cc\n+++ b/pw_kvs/flash.cc\n"
            "@@ -1 +1 @@\n-int x = 0;\n+int x = 2;\n"
        )
        merge_bases: dict[str, str] = {}
        diffs: dict[str, str] = {}
        git_status = ""
        seen_diff_specs: list[str] = []

        def fake_git_run(
            cmd: Sequence[str], **kwargs: Any
        ) -> subprocess.CompletedProcess[str]:
            self.assertEqual(list(cmd[:3]), ["git", "-C", str(git_repo)])
            env = kwargs.get("env", {})
            self.assertEqual(env.get("GIT_OPTIONAL_LOCKS"), "0")
            self.assertEqual(env.get("GIT_CONFIG_NOSYSTEM"), "1")
            self.assertEqual(env.get("GIT_CONFIG_COUNT"), "2")
            self.assertEqual(kwargs.get("encoding"), "utf-8")
            args = tuple(cmd[3:])
            if args[:3] == ("rev-parse", "--verify", "--quiet"):
                ref = args[3]
                if ref not in merge_bases:
                    raise subprocess.CalledProcessError(
                        1, cmd, stderr="fatal: Needed a single revision\n"
                    )
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=f"{merge_bases[ref]}\n", stderr=""
                )
            if args[0] == "merge-base":
                ref = args[1]
                if ref not in merge_bases:
                    raise subprocess.CalledProcessError(
                        1, cmd, stderr=f"fatal: Not a valid object name {ref}\n"
                    )
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=f"{merge_bases[ref]}\n", stderr=""
                )
            if args == ("status", "--porcelain"):
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=git_status, stderr=""
                )
            if args[:6] == (
                "-c",
                "core.quotepath=false",
                "diff",
                "--no-ext-diff",
                "--src-prefix=a/",
                "--dst-prefix=b/",
            ):
                seen_diff_specs.append(args[6])
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=diffs.get(args[6], ""), stderr=""
                )
            if args == ("rev-parse", "HEAD"):
                return subprocess.CompletedProcess(
                    cmd, 0, stdout="head_sha\n", stderr=""
                )
            if args == ("log", "-1", "--format=%B", "HEAD"):
                return subprocess.CompletedProcess(
                    cmd, 0, stdout="pw_kvs: Update x\n", stderr=""
                )
            raise AssertionError(f"Unexpected git args: {args}")

        with mock.patch.object(
            subprocess, "run", autospec=True, side_effect=fake_git_run
        ):
            # Single commit with no HEAD~1 -> git_diff_failed.
            err_no_parent = self._run_cli_error(
                ["plan", "--repo-root", str(git_repo)]
            )
            self.assertIn("code: git_diff_failed", err_no_parent)

            # Untracked file emits warning in HUMAN stderr and AGENT output.
            merge_bases["HEAD~1"] = "base_sha"
            git_status = "?? untracked.cc\n"
            diffs["base_sha...HEAD"] = committed_diff
            out_dir_1 = self.tmp_dir / "git_out_1"
            human_out, human_err = self._run_cli_with_stderr(
                [
                    "plan",
                    "--repo-root",
                    str(git_repo),
                    "--out-dir",
                    str(out_dir_1),
                ]
            )
            self.assertIn("Planned 1 review prompt(s)", human_out)
            self.assertIn(
                "warning: base ref 'origin/main' not found", human_err
            )
            self.assertIn(
                "warning: untracked files excluded: untracked.cc", human_err
            )
            self.assertEqual(seen_diff_specs[-1], "base_sha...HEAD")
            restored = run.RunDir(out_dir_1).load_manifest().plan
            self.assertIn("pw_kvs: Update x", restored.commit_message)

            # Tracked dirty edit uses `git diff --no-ext-diff <merge_base>`.
            git_status = " M pw_kvs/flash.cc\n?? untracked.cc\n"
            diffs["base_sha"] = dirty_diff
            out_dir_2 = self.tmp_dir / "git_out_2"
            agent_out, agent_err = self._run_cli_with_stderr(
                f"plan --agent --repo-root {git_repo} --out-dir {out_dir_2}"
            )
            self.assertEqual(agent_err, "")
            self.assertIn(
                "warnings: base ref 'origin/main' not found", agent_out
            )
            self.assertEqual(seen_diff_specs[-1], "base_sha")
            self.assertIn(
                "int x = 2;",
                (out_dir_2 / "target.patch").read_text(encoding="utf-8"),
            )

            # Dirty edit on base_ref HEAD omits upstream commit message.
            merge_bases["HEAD"] = "head_sha"
            diffs["head_sha"] = dirty_diff
            out_dir_3 = self.tmp_dir / "git_out_3"
            self._run_cli_text(
                f"plan --agent --repo-root {git_repo} --base-ref HEAD "
                f"--out-dir {out_dir_3}"
            )
            dirty_head = run.RunDir(out_dir_3).load_manifest().plan
            self.assertEqual(dirty_head.commit_message, "")

            # Clean tree matching base_ref HEAD -> empty_diff + untracked hint.
            git_status = "?? untracked.cc\n"
            diffs["head_sha...HEAD"] = ""
            empty_err = self._run_cli_error(
                f"plan --repo-root {git_repo} --base-ref HEAD"
            )
            self.assertIn("code: empty_diff", empty_err)
            self.assertIn("git add -N", empty_err)

            # Explicit missing --base-ref fails instead of using HEAD~1.
            missing_ref_err = self._run_cli_error(
                f"plan --repo-root {git_repo} --base-ref refs/does-not-exist"
            )
            self.assertIn("code: git_diff_failed", missing_ref_err)

            # Leading-dash or empty base_ref -> invalid_base_ref error.
            for bad_ref in ("--upload-pack=evil", ""):
                with self.subTest(bad_ref=bad_ref):
                    bad_ref_err = self._run_cli_error(
                        [
                            "plan",
                            "--repo-root",
                            str(git_repo),
                            f"--base-ref={bad_ref}",
                        ]
                    )
                    self.assertIn("code: invalid_base_ref", bad_ref_err)

        # Missing `git` executable on PATH translates to git_diff_failed.
        with mock.patch.object(
            subprocess,
            "run",
            autospec=True,
            side_effect=FileNotFoundError("git"),
        ):
            no_git_err = self._run_cli_error(
                ["plan", "--repo-root", str(git_repo)]
            )
        self.assertIn("code: git_diff_failed", no_git_err)
        self.assertIn("git executable not found", no_git_err)

    def test_cli_lint_explicit_path_and_error_handling(self) -> None:
        """Verifies explicit `cli lint <path>` and 3-line error output."""
        suite_path = self.tmp_dir / "custom_suite.yaml"
        _write_minimal_suite(suite_path, "custom-suite")
        lint_out = self._run_cli_text(
            f"lint --agent --repo-root {self.tmp_dir} {suite_path}"
        )
        self.assertIn("suites: 1\nrules: 1\n", lint_out)

        err_msg = self._run_cli_error(
            f"plan --repo-root {self.tmp_dir} "
            f"--patch-file {self.tmp_dir / 'missing.patch'} "
            f"--out-dir {self.tmp_dir / 'out'}"
        )
        self.assertIn("error:", err_msg)
        self.assertIn("code: patch_not_found", err_msg)
        self.assertIn("hint:", err_msg)
        self.assertNotIn("--help", err_msg)

        bad_root_err = self._run_cli_error(
            f"plan --repo-root {self.tmp_dir / 'missing_root'} "
            f"--patch-file {suite_path}"
        )
        self.assertIn("code: repo_root_not_found", bad_root_err)

        bad_args_err = self._run_cli_error(["report", "--unknown-flag"])
        self.assertIn("error:", bad_args_err)
        self.assertIn("code: invalid_arguments", bad_args_err)
        self.assertIn("hint: usage:", bad_args_err)
        self.assertNotIn("--help", bad_args_err)

        missing_cmd_err = self._run_cli_error([])
        self.assertIn("code: invalid_arguments", missing_cmd_err)
        self.assertIn("{plan,respond,verify,report,lint}", missing_cmd_err)
        self.assertNotIn("--help", missing_cmd_err)

        for cmd in ("respond", "verify"):
            with self.subTest(cmd=cmd):
                err = self._run_cli_error([cmd, "--all"])
                self.assertIn("code: invalid_arguments", err)

        # Verify manifest_not_found, file_not_found, and invalid_input.
        missing_report = self._run_cli_error(
            ["report", "--out-dir", str(self.tmp_dir / "no_such_dir")]
        )
        self.assertIn("code: manifest_not_found", missing_report)

        missing_msg_err = self._run_cli_error(
            [
                "plan",
                "--repo-root",
                str(self.tmp_dir),
                "--patch-file",
                str(suite_path),
                "--commit-message-file",
                str(self.tmp_dir / "missing_msg.txt"),
            ]
        )
        self.assertIn("code: file_not_found", missing_msg_err)
        self.assertIn("Commit message file not found:", missing_msg_err)
        self.assertIn("--commit-message-file", missing_msg_err)

        bad_suite = self.tmp_dir / "bad_suite.yaml"
        bad_suite.write_text("schema_version: 1\n", encoding="utf-8")
        bad_lint = self._run_cli_error(
            ["lint", "--repo-root", str(self.tmp_dir), str(bad_suite)]
        )
        self.assertIn("code: invalid_input", bad_lint)

        with mock.patch.object(
            subprocess,
            "run",
            autospec=True,
            side_effect=subprocess.TimeoutExpired(cmd="git", timeout=30),
        ):
            timeout_err = self._run_cli_error(
                ["plan", "--repo-root", str(self.tmp_dir)]
            )
            self.assertIn("code: git_timeout", timeout_err)

        # `find_repo_root` errors map to git_diff_failed / not_a_git_repo /
        # git_timeout.
        self.addCleanup(cli_git.find_repo_root.cache_clear)
        root_err_cases: tuple[tuple[Exception, str], ...] = (
            (FileNotFoundError("git"), "git_diff_failed"),
            (
                subprocess.CalledProcessError(
                    128, ["git"], stderr="fatal: not a git repository\n"
                ),
                "not_a_git_repo",
            ),
            (
                subprocess.CalledProcessError(
                    128,
                    ["git"],
                    stderr="fatal: detected dubious ownership in repository\n",
                ),
                "git_diff_failed",
            ),
            (
                subprocess.TimeoutExpired(cmd="git", timeout=30),
                "git_timeout",
            ),
        )
        for exc, expected_code in root_err_cases:
            with self.subTest(
                exc=type(exc).__name__, expected_code=expected_code
            ):
                cli_git.find_repo_root.cache_clear()
                with mock.patch.object(
                    subprocess, "run", autospec=True, side_effect=exc
                ):
                    err = self._run_cli_error(["plan"])
                self.assertIn(f"code: {expected_code}", err)

        # Uncaught `CalledProcessError` in `cli.main` maps to git_diff_failed.
        with mock.patch.object(
            cli_git,
            "discover_git_diff",
            autospec=True,
            side_effect=subprocess.CalledProcessError(
                128, ["git", "rev-parse", "HEAD"], stderr="fatal: bad HEAD\n"
            ),
        ):
            top_err = self._run_cli_error(
                ["plan", "--repo-root", str(self.tmp_dir)]
            )
        self.assertIn("code: git_diff_failed", top_err)
        self.assertIn("fatal: bad HEAD", top_err)

    def test_cli_all_flag_unfolds_plan_and_report(self) -> None:
        """Verifies `--all` unfolds rules/pruned/suppressed/checklist."""
        suite_path = self.tmp_dir / "pw_review/suites/pw_cpp_core.yaml"
        suite_path.parent.mkdir(parents=True, exist_ok=True)
        suite_path.write_text(
            textwrap.dedent(
                """\
                schema_version: 1
                suite_id: pw-cpp-core
                title: C++ Core
                scope: ['**/*.cc']
                sections:
                  - title: Checks
                    rules:
                      - id: active-rule
                        title: Active rule
                        guidance: Verify active rule holds.
                      - id: pruned-rule
                        title: Pruned rule
                        triggers: ['NEVER_MATCHES']
                        guidance: Verify pruned rule holds.
                """
            ),
            encoding="utf-8",
        )
        patch_path = self.tmp_dir / "change.patch"
        patch_path.write_text(
            "diff --git a/pw_kvs/flash.cc b/pw_kvs/flash.cc\n"
            "--- a/pw_kvs/flash.cc\n+++ b/pw_kvs/flash.cc\n"
            "@@ -1,1 +1,2 @@\n int x = 0;\n+int y = 1;\n",
            encoding="utf-8",
        )
        human_out_dir = self.tmp_dir / "all_human"
        plan_human = self._run_cli_text(
            f"plan --all --repo-root {self.tmp_dir} "
            f"--patch-file {patch_path} --out-dir {human_out_dir}"
        )
        self.assertIn("    rules: pw-cpp-core/active-rule", plan_human)
        self.assertIn("    pruned: pw-cpp-core/pruned-rule", plan_human)

        agent_out_dir = self.tmp_dir / "all_agent"
        plan_agent = self._run_cli_text(
            f"plan --all --agent --repo-root {self.tmp_dir} "
            f"--patch-file {patch_path} --out-dir {agent_out_dir}"
        )
        self.assertIn("  rules: pw-cpp-core/active-rule", plan_agent)
        self.assertIn("  pruned: pw-cpp-core/pruned-rule", plan_agent)
        self.assertIn("  files: pw_kvs/flash.cc", plan_agent)

        out_of_diff_yaml = (
            "findings:\n"
            "  - rule: active-rule\n"
            "    file: pw_kvs/flash.cc\n"
            "    line: 99\n"
            "    severity: should-fix\n"
            "    scope: out-of-diff\n"
            "    issue: Pre-existing issue outside this diff.\n"
        )
        self._run_cli_text(
            f"respond --out-dir {agent_out_dir} --prompt-id pw-cpp-core "
            "--input -",
            stdin_text=out_of_diff_yaml,
        )

        report_human_default = self._run_cli_text(
            f"report --out-dir {agent_out_dir}"
        )
        self.assertNotIn("## Checklist Audit", report_human_default)
        self.assertNotIn(
            "## Suppressed & Filtered Findings", report_human_default
        )

        report_human_all = self._run_cli_text(
            f"report --all --out-dir {agent_out_dir}"
        )
        self.assertIn("## Checklist Audit", report_human_all)
        self.assertIn("## Suppressed & Filtered Findings", report_human_all)
        self.assertIn("`pw-cpp-core/active-rule`", report_human_all)

        report_agent_default = self._run_cli_text(
            f"report --agent --out-dir {agent_out_dir}"
        )
        self.assertNotIn("## suppressed (", report_agent_default)
        self.assertNotIn("## checklist (", report_agent_default)

        report_agent_all = self._run_cli_text(
            f"report --all --agent --out-dir {agent_out_dir}"
        )
        self.assertIn("## suppressed (1;", report_agent_all)
        self.assertIn("OUT_OF_DIFF", report_agent_all)
        self.assertIn("## checklist (1/1 complete;", report_agent_all)

    def _write_respond_test_plan(self, out_dir: Path) -> run.RunDir:
        r_alloc = suite.Rule(
            id="no-dynamic-allocation",
            suite_id="test-suite",
            section_title="Memory",
            title="No dynamic allocation",
            guidance="Avoid heap allocation.",
            severity=suite.Severity.BLOCKING,
            category=suite.Category.SIZE,
            doc="https://pigweed.dev/style/",
        )
        r_status = suite.Rule(
            id="error-handling",
            suite_id="test-suite",
            section_title="Errors",
            title="Error handling",
            guidance="Return pw::Status.",
            doc="https://pigweed.dev/style/",
        )
        r_risk = suite.Rule(
            id="api-risk",
            suite_id="test-suite",
            section_title="Risk",
            title="Public API blast radius",
            guidance="Evaluate public API risk.",
            rubric=suite.RiskRubric(
                na="No API changes.",
                low="Additive internal helper.",
                medium="New public method.",
                high="Breaking public header change.",
            ),
        )
        file_diffs = diff.parse_unified_diff(
            "diff --git a/pw_kvs/flash_memory.cc b/pw_kvs/flash_memory.cc\n"
            "--- a/pw_kvs/flash_memory.cc\n"
            "+++ b/pw_kvs/flash_memory.cc\n"
            "@@ -10,2 +10,3 @@ namespace pw::kvs {\n"
            " void Foo() {\n"
            "+  std::vector<int> scratch;\n"
            " }\n"
        )
        review_plan = plan.ReviewPlan(
            repo_root=self.tmp_dir,
            base_ref="HEAD~1",
            patch_path=out_dir / "target.patch",
            commit_message="",
            prompts=(
                plan.ReviewPrompt(
                    prompt_id="pw-clean",
                    title="Clean",
                    rule_ids=(r_status.rule_id,),
                ),
                plan.ReviewPrompt(
                    prompt_id="pw-cpp-core",
                    title="C++ Core",
                    rule_ids=(
                        r_alloc.rule_id,
                        r_status.rule_id,
                        r_risk.rule_id,
                    ),
                ),
            ),
            rules_by_id={r.rule_id: r for r in (r_alloc, r_status, r_risk)},
            files_by_path={f.path: f for f in file_diffs},
        )
        run_dir, _ = run.RunDir.create(out_dir, review_plan)
        return run_dir

    def test_cli_respond_and_verify_validation_errors(self) -> None:
        """Verifies `respond` and `verify` error codes without side effects."""
        empty_dir = self.tmp_dir / "empty_out"
        empty_dir.mkdir()
        ver_sample = f"verify --out-dir {empty_dir} --input -"
        ver_one = "verdicts:\n  F01:\n    decision: CONFIRMED\n    reason: R\n"
        self.assertIn(
            "code: manifest_not_found",
            self._run_cli_error(
                f"respond --out-dir {empty_dir} --prompt-id p --pass".split()
            ),
        )
        self.assertIn(
            "code: manifest_not_found",
            self._run_cli_error(ver_sample.split(), stdin_text=ver_one),
        )
        self._write_respond_test_plan(empty_dir)
        self.assertIn(
            "code: verifier_prompt_not_found",
            self._run_cli_error(ver_sample.split(), stdin_text=ver_one),
        )

        out_dir = self.tmp_dir / "cli_respond_errors"
        self._write_respond_test_plan(out_dir)
        ver_dir = self.tmp_dir / "cli_verify_errors"
        ver_run_dir = self._write_respond_test_plan(ver_dir)
        self._run_cli_text(
            f"respond --out-dir {ver_dir} --prompt-id pw-clean --pass"
        )
        self._run_cli_text(
            f"respond --out-dir {ver_dir} --prompt-id pw-cpp-core --input -",
            stdin_text=textwrap.dedent(
                """\
                risk:
                  api-risk: {level: low, evidence: Ok.}
                findings:
                  - rule: no-dynamic-allocation
                    file: pw_kvs/flash_memory.cc
                    line: 11
                    severity: blocking
                    issue: First issue
                  - rule: error-handling
                    file: pw_kvs/flash_memory.cc
                    line: 12
                    severity: should-fix
                    issue: Second issue
                """
            ),
        )
        self._run_cli_text(f"report --out-dir {ver_dir}")
        rp = f"respond --out-dir {out_dir} --prompt-id pw-cpp-core"
        vp = f"verify --out-dir {ver_dir} --input -"
        fc = "pw_kvs/flash_memory.cc"
        missing_in = self.tmp_dir / "missing.yaml"

        def _resp_yaml(path: str, line: int, extra: str = "") -> str:
            return (
                "risk:\n  api-risk: {level: low, evidence: Ok.}\n"
                "findings:\n"
                "  - rule: no-dynamic-allocation\n"
                f"    file: {path}\n"
                f"    line: {line}\n"
                "    severity: blocking\n"
                "    issue: Problem\n"
                f"{extra}"
            )

        cases: tuple[tuple[str, str | None, str, str], ...] = (
            (
                f"respond --out-dir {out_dir} --prompt-id bogus --pass",
                None,
                "unknown_prompt_id",
                "pw-cpp-core",
            ),
            (
                f"{rp} --pass",
                None,
                "missing_risk_evaluation",
                "requires a `risk:` entry",
            ),
            (rp, None, "missing_arguments", "respond requires --pass"),
            (
                f"{rp} --input -",
                _resp_yaml("pw_kvs/unrelated.cc", 11),
                "invalid_finding_file",
                fc,
            ),
            (
                f"{rp} --input -",
                _resp_yaml(fc, 99),
                "line_not_in_diff",
                "10-12 (or set scope: out-of-diff)",
            ),
            (
                f"{rp} --input {missing_in}",
                None,
                "input_not_found",
                "Input file not found",
            ),
            (
                f"{rp} --input - --pass",
                "findings: []\n",
                "conflicting_flags",
                "--input cannot be combined",
            ),
            (
                f"{rp} --input -",
                "unexpected_key: 123\n",
                "invalid_input",
                "Schema validation failed",
            ),
            (
                f"{rp} --input -",
                "findings: [unclosed\n",
                "invalid_yaml",
                "Invalid YAML syntax",
            ),
            (
                f"respond --out-dir {ver_dir} --prompt-id pw-clean --pass",
                None,
                "verification_already_started",
                "Pass-2 verification has already started",
            ),
            (
                f"verify --out-dir {ver_dir}",
                None,
                "invalid_arguments",
                "--input",
            ),
            (
                vp,
                "verdicts: [unclosed\n",
                "invalid_yaml",
                "Invalid YAML syntax",
            ),
            (
                vp,
                "verdicts: {}\n",
                "invalid_input",
                "Schema validation failed",
            ),
            (
                vp,
                "verdicts:\n  F01: {decision: BOGUS, reason: x}\n",
                "invalid_decision",
                "CONFIRMED|REFUTED",
            ),
            (
                vp,
                ver_one,
                "missing_verdicts",
                "Missing verdicts for candidate finding(s): F02",
            ),
            (
                vp,
                (
                    "verdicts:\n"
                    "  F01: {decision: CONFIRMED, reason: Real}\n"
                    "  F02: {decision: DUPLICATE, reason: Dup}\n"
                    "  F99: {decision: REFUTED, reason: Extra}\n"
                ),
                "unknown_verdict_id",
                "F99",
            ),
            (
                vp,
                (
                    "verdicts:\n"
                    "  F01: {decision: CONFIRMED, reason: Real, "
                    "anchor_line: 99}\n"
                    "  F02: {decision: DUPLICATE, reason: Dup}\n"
                ),
                "line_not_in_diff",
                "10-12",
            ),
        )
        for cmd_str, stdin_data, expected_code, expected_substr in cases:
            with self.subTest(expected_code=expected_code, cmd=cmd_str):
                err_msg = self._run_cli_error(
                    cmd_str.split(), stdin_text=stdin_data
                )
                self.assertIn(f"code: {expected_code}", err_msg)
                self.assertIn(expected_substr, err_msg)

        self.assertFalse((out_dir / "pw-cpp-core.response.json").exists())
        # Why: astroid misinfers RunDir.create @classmethod tuple return.
        # pylint: disable=no-member
        self.assertFalse(ver_run_dir.verifier_response_path.exists())
        # pylint: enable=no-member
        out_of_diff_ok = self._run_cli_text(
            f"{rp} --agent --input -",
            stdin_text=_resp_yaml(fc, 99, "    scope: out-of-diff\n"),
        )
        self.assertIn("receipt: respond\n", out_of_diff_ok)

    # Why: astroid misinfers RunDir.create @classmethod tuple return via helper.
    # pylint: disable=no-member
    def test_cli_respond_and_verify_subcommands(self) -> None:
        """Verifies `respond` (`--pass`, `--input`) and `verify`."""
        out_dir = self.tmp_dir / "cli_yaml_stdin"
        run_dir = self._write_respond_test_plan(out_dir)
        clean_human = self._run_cli_text(
            f"respond --out-dir {out_dir} --prompt-id pw-clean --pass"
        )
        self.assertIn(
            "Recorded pw-clean (1 rule(s), 0 finding(s))", clean_human
        )

        # `risk:`-only file input satisfies risk rules with implicit PASS.
        risk_file = self.tmp_dir / "risk_only.yaml"
        risk_file.write_text(
            "risk:\n  api-risk:\n    level: low\n"
            "    evidence: Internal helper.\n",
            encoding="utf-8",
        )
        file_resp = self._run_cli_text(
            f"respond --out-dir {out_dir} --prompt-id pw-cpp-core "
            f"--input {risk_file}"
        )
        self.assertIn(
            "Recorded pw-cpp-core (3 rule(s), 0 finding(s))", file_resp
        )

        respond_yaml = textwrap.dedent(
            """\
            risk:
              api-risk:
                level: medium
                evidence: Adds public FlashMemory::Write overload.
            findings:
              - rule: no-dynamic-allocation
                file: pw_kvs/flash_memory.cc
                line: 11
                severity: blocking
                issue: Avoid std::vector in core module.
                suggestion: |
                  pw::Vector<int, 4> scratch;
                  scratch.push_back(1);
            """
        )
        resp_out = self._run_cli_text(
            f"respond --agent --out-dir {out_dir} --prompt-id pw-cpp-core "
            "--input -",
            stdin_text=respond_yaml,
        )
        self.assertIn("receipt: respond\n", resp_out)
        self.assertIn("rules_evaluated: 3\n", resp_out)
        self.assertIn("findings: 1\n", resp_out)

        saved_resp = json.loads(
            run_dir.response_path("pw-cpp-core").read_text(encoding="utf-8")
        )
        self.assertEqual(
            saved_resp["rules"]["test-suite/error-handling"]["status"], "PASS"
        )
        self.assertEqual(
            saved_resp["rules"]["test-suite/api-risk"]["risk_level"], "medium"
        )
        self.assertEqual(
            saved_resp["rules"]["test-suite/no-dynamic-allocation"]["findings"][
                0
            ]["suggestion"],
            "pw::Vector<int, 4> scratch;\nscratch.push_back(1);",
        )

        pending_human = self._run_cli_text(f"report --out-dir {out_dir}")
        self.assertIn(
            "Pending verification (PENDING_VERIFICATION)", pending_human
        )

        verify_yaml = (
            "verdicts:\n"
            "  F01:\n"
            "    decision: CONFIRMED\n"
            "    reason: 'CONFIRMED: std::vector used at flash_memory.cc:12'\n"
            "    severity: should_fix\n"
            "    anchor_line: 12\n"
        )
        ver_human = self._run_cli_text(
            ["verify", "--out-dir", str(out_dir), "--input", "-"],
            stdin_text=verify_yaml,
        )
        self.assertIn("Recorded 1 verifier verdict(s)", ver_human)
        self.assertIn("confirmed: 1", ver_human)
        self.assertIn(
            f"report --out-dir {shlex.quote(str(out_dir))}", ver_human
        )
        ver_out = self._run_cli_text(
            ["verify", "--agent", "--out-dir", str(out_dir), "--input", "-"],
            stdin_text=verify_yaml,
        )
        self.assertIn("receipt: verify\n", ver_out)
        self.assertIn("confirmed: 1\n", ver_out)

        pass2 = run_dir.evaluate_report()
        self.assertIsNone(pass2.pending_verifier_prompt)
        self.assertEqual(pass2.verdict, report.ReviewVerdict.NEEDS_FIXES)
        self.assertEqual(
            pass2.findings[0].disposition, findings.Disposition.FIX_NOW
        )
        self.assertEqual(pass2.findings[0].severity, suite.Severity.SHOULD_FIX)
        self.assertEqual(pass2.findings[0].line, 12)

    def test_cli_hardening_envelope_agent_flag_tty_and_bwd(self) -> None:
        """Verifies single-line errors, top-level --agent, TTY guard, BWD."""
        formatted = cli.format_error(
            errors.ReviewerError(
                "line1\nhint: spoofed",
                code="bad\ncode",
                hint="fix\nit",
            )
        )
        self.assertEqual(
            formatted.splitlines(),
            [
                "error: line1 hint: spoofed",
                "code: bad code",
                "hint: fix it",
            ],
        )

        top_parser = cli_parser.build_parser()
        plan_args = ["--patch-file", "a.patch", "--repo-root", "."]
        self.assertTrue(
            top_parser.parse_args(["--agent", "plan", *plan_args]).agent
        )
        self.assertTrue(
            top_parser.parse_args(["plan", "--agent", *plan_args]).agent
        )
        self.assertFalse(top_parser.parse_args(["plan", *plan_args]).agent)
        help_buf = io.StringIO()
        with (
            contextlib.redirect_stdout(help_buf),
            self.assertRaises(SystemExit),
        ):
            top_parser.parse_args(["plan", "--help"])
        self.assertIn(
            "--repo-root must match the patch's tree",
            " ".join(help_buf.getvalue().split()),
        )

        out_dir = self.tmp_dir / "tty_run"
        self._write_respond_test_plan(out_dir)

        class _TtyStream(io.StringIO):
            def isatty(self) -> bool:
                return True

        stderr = io.StringIO()
        with (
            mock.patch.object(sys, "stdin", _TtyStream("")),
            contextlib.redirect_stderr(stderr),
        ):
            rc = cli.main(
                [
                    "respond",
                    "--out-dir",
                    str(out_dir),
                    "--prompt-id",
                    "pw-cpp-core",
                    "--input",
                    "-",
                ]
            )
        self.assertEqual(rc, 1)
        self.assertIn("code: empty_stdin", stderr.getvalue())

        bwd_err = io.StringIO()
        with (
            mock.patch.dict(
                os.environ,
                {"BUILD_WORKING_DIRECTORY": str(self.tmp_dir / "no_such_bwd")},
            ),
            contextlib.redirect_stderr(bwd_err),
        ):
            rc = cli.main(None)
        self.assertEqual(rc, 1)
        self.assertIn("code: file_not_found", bwd_err.getvalue())

    def test_cli_plan_warns_on_empty_suites_and_rejects_garbage_patch(
        self,
    ) -> None:
        """Verifies empty-suite warning, human uncovered_files, bad patch."""
        empty_repo = self.tmp_dir / "no_suites_repo"
        empty_repo.mkdir()
        patch = self.tmp_dir / "valid.patch"
        patch.write_text(
            "diff --git a/pw_kvs/a.cc b/pw_kvs/a.cc\n"
            "--- a/pw_kvs/a.cc\n+++ b/pw_kvs/a.cc\n"
            "@@ -1,1 +1,2 @@\n int x = 1;\n+int y = 2;\n",
            encoding="utf-8",
        )
        err_buf = io.StringIO()
        with contextlib.redirect_stderr(err_buf):
            out_human = self._run_cli_text(
                [
                    "plan",
                    "--repo-root",
                    str(empty_repo),
                    "--patch-file",
                    str(patch),
                    "--out-dir",
                    str(self.tmp_dir / "empty_plan_out"),
                ]
            )
        self.assertIn("Uncovered files: pw_kvs/a.cc", out_human)
        self.assertIn("warning: no review suites found", err_buf.getvalue())

        garbage = self.tmp_dir / "garbage.patch"
        garbage.write_text("not a diff\n", encoding="utf-8")
        err = self._run_cli_error(
            [
                "plan",
                "--repo-root",
                str(empty_repo),
                "--patch-file",
                str(garbage),
                "--out-dir",
                str(self.tmp_dir / "garbage_out"),
            ]
        )
        self.assertIn("code: invalid_input", err)
        self.assertIn("no unified diff headers", err)

    def test_cli_plan_and_lint_local_review_yaml(self) -> None:
        """Verifies CLI `plan` discovers and `lint` roots local REVIEW.yaml."""
        local_suite = self.tmp_dir / "pw_kvs/REVIEW.yaml"
        _write_minimal_suite(local_suite, "pw-kvs")
        lint_out = self._run_cli_text(
            f"lint --agent --repo-root {self.tmp_dir} {local_suite}"
        )
        self.assertIn("suites: 1\nrules: 1\n", lint_out)

        patch_path = self.tmp_dir / "local.patch"
        patch_path.write_text(
            "diff --git a/pw_kvs/flash.cc b/pw_kvs/flash.cc\n"
            "--- a/pw_kvs/flash.cc\n+++ b/pw_kvs/flash.cc\n"
            "@@ -1,1 +1,2 @@\n int x = 0;\n+int y = 1;\n",
            encoding="utf-8",
        )
        out_dir = self.tmp_dir / "local_out"
        plan_out = self._run_cli_text(
            f"plan --agent --repo-root {self.tmp_dir} "
            f"--patch-file {patch_path} --out-dir {out_dir}"
        )
        self.assertIn("prompts: 1\n", plan_out)
        self.assertIn("- pw-kvs |", plan_out)


if __name__ == "__main__":
    unittest.main()
