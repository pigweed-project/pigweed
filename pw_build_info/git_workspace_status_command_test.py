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
"""Tests for pw_build_info/git_workspace_status_command.sh."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


def _locate_script() -> Path:
    candidates = [
        Path("pw_build_info/git_workspace_status_command.sh"),
        Path(__file__).parent / "git_workspace_status_command.sh",
        Path(__file__).resolve().parent / "git_workspace_status_command.sh",
    ]
    for candidate in candidates:
        if candidate.is_file():
            return candidate.resolve()
    raise FileNotFoundError("Could not locate git_workspace_status_command.sh")


def _isolated_git_env(ceiling: Path | None = None) -> dict[str, str]:
    # Drop any inherited GIT_* variables (GIT_DIR, GIT_WORK_TREE, hook or
    # config overrides) so the caller's environment cannot leak into the
    # temporary repositories.
    env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
    env.update(
        {
            "GIT_AUTHOR_NAME": "Test User",
            "GIT_AUTHOR_EMAIL": "test@example.com",
            "GIT_COMMITTER_NAME": "Test User",
            "GIT_COMMITTER_EMAIL": "test@example.com",
            "GIT_CONFIG_GLOBAL": "/dev/null",
            "GIT_CONFIG_SYSTEM": "/dev/null",
            "GIT_CONFIG_NOSYSTEM": "1",
        }
    )
    if ceiling is not None:
        env["GIT_CEILING_DIRECTORIES"] = str(ceiling)
    return env


def _run_git(cwd: Path, *args: str) -> str:
    proc = subprocess.run(
        ["git", *args],
        cwd=cwd,
        env=_isolated_git_env(ceiling=cwd.parent),
        check=True,
        capture_output=True,
        text=True,
    )
    return proc.stdout.strip()


def _run_status_script(cwd: Path) -> dict[str, str]:
    script = _locate_script()
    proc = subprocess.run(
        [str(script)],
        cwd=cwd,
        env=_isolated_git_env(ceiling=cwd.parent),
        check=True,
        capture_output=True,
        text=True,
    )
    parsed: dict[str, str] = {}
    for raw_line in proc.stdout.splitlines():
        key, sep, value = raw_line.partition(" ")
        if key:
            parsed[key] = value if sep else ""
    return parsed


class GitWorkspaceStatusCommandTest(unittest.TestCase):
    """Integration tests for git_workspace_status_command.sh."""

    def setUp(self) -> None:
        super().setUp()
        # Bazel's test sandbox does not always have git on PATH.
        if shutil.which("git") is None:
            self.skipTest("git is not available")

    def test_non_git_directory_emits_unknown(self) -> None:
        """Verifies running outside a git repository emits an unknown block."""
        with tempfile.TemporaryDirectory() as tmp:
            outer_repo = Path(tmp)
            _run_git(outer_repo, "init", "-q", "-b", "main")
            _run_git(outer_repo, "commit", "-q", "--allow-empty", "-m", "init")
            non_git_dir = outer_repo / "nested_non_git"
            non_git_dir.mkdir()
            # GIT_CEILING_DIRECTORIES stops discovery at outer_repo, so the
            # nested directory is not a git checkout.
            status = _run_status_script(non_git_dir)
            self.assertEqual(
                status,
                {
                    "STABLE_GIT_COMMIT": "unknown",
                    "STABLE_GIT_TREE_DIRTY": "1",
                    "STABLE_GIT_BRANCH": "unknown",
                    "STABLE_GIT_UPSTREAM": "unknown",
                    "STABLE_GIT_MERGE_BASE": "unknown",
                    "STABLE_GIT_LOCAL_COMMIT_COUNT": "0",
                    "STABLE_GIT_LOCAL_COMMITS": "",
                },
            )

    def test_clean_branch_local_commits_and_trailers(self) -> None:
        """Verifies clean branch metadata, local commits, and trailers."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "feat")
            _run_git(
                repo,
                "remote",
                "add",
                "origin",
                "https://example.invalid/repo.git",
            )
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "base")
            base_rev = _run_git(repo, "rev-parse", "HEAD")
            _run_git(repo, "update-ref", "refs/remotes/origin/main", base_rev)
            _run_git(repo, "branch", "--set-upstream-to=origin/main", "feat")

            tracked = repo / "tracked.txt"
            tracked.write_text("clean\n", encoding="utf-8")
            _run_git(repo, "add", "tracked.txt")
            _run_git(
                repo,
                "commit",
                "-q",
                "-m",
                (
                    "pw_foo: First\tchange\n\n"
                    "Reviewed-on: https://pwrev.dev/100\n"
                    "Change-Id: I1111111111111111111111111111111111111111"
                ),
            )
            _run_git(
                repo,
                "commit",
                "-q",
                "--allow-empty",
                "-m",
                (
                    "pw_bar: Top change\n\n"
                    "Change-Id: I2222222222222222222222222222222222222222"
                ),
            )
            head_rev = _run_git(repo, "rev-parse", "HEAD")

            clean = _run_status_script(repo)
            self.assertEqual(clean["STABLE_GIT_COMMIT"], head_rev)
            self.assertEqual(clean["STABLE_GIT_TREE_DIRTY"], "0")
            self.assertEqual(clean["STABLE_GIT_BRANCH"], "feat")
            self.assertEqual(clean["STABLE_GIT_UPSTREAM"], "origin/main")
            self.assertEqual(clean["STABLE_GIT_MERGE_BASE"], base_rev)
            self.assertEqual(clean["STABLE_GIT_LOCAL_COMMIT_COUNT"], "2")

            self.assertNotIn("\x1e", clean["STABLE_GIT_LOCAL_COMMITS"])
            entries = clean["STABLE_GIT_LOCAL_COMMITS"].split("\t")
            self.assertEqual(len(entries), 2)
            self.assertTrue(
                entries[0].startswith(f"{head_rev[:12]} pw_bar: Top change")
            )
            self.assertIn(
                "Change-Id: I2222222222222222222222222222222222222222",
                entries[0],
            )
            self.assertIn("pw_foo: First change", entries[1])
            self.assertIn("Reviewed-on: https://pwrev.dev/100", entries[1])

    def test_untracked_file_does_not_mark_tree_dirty(self) -> None:
        """Verifies untracked files leave STABLE_GIT_TREE_DIRTY at 0."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "main")
            tracked = repo / "tracked.txt"
            tracked.write_text("clean\n", encoding="utf-8")
            _run_git(repo, "add", "tracked.txt")
            _run_git(repo, "commit", "-q", "-m", "init")

            (repo / "untracked.txt").write_text("untracked\n", encoding="utf-8")
            status = _run_status_script(repo)
            self.assertEqual(status["STABLE_GIT_TREE_DIRTY"], "0")

    def test_modified_tracked_file_marks_tree_dirty(self) -> None:
        """Verifies modifying a tracked file sets STABLE_GIT_TREE_DIRTY to 1."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "main")
            tracked = repo / "tracked.txt"
            tracked.write_text("clean\n", encoding="utf-8")
            _run_git(repo, "add", "tracked.txt")
            _run_git(repo, "commit", "-q", "-m", "init")

            tracked.write_text("dirty\n", encoding="utf-8")
            status = _run_status_script(repo)
            self.assertEqual(status["STABLE_GIT_TREE_DIRTY"], "1")

    def test_detached_head_without_origin_head_is_unknown(self) -> None:
        """Verifies detached HEAD does not guess origin/main as upstream."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "main")
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "base")
            base_rev = _run_git(repo, "rev-parse", "HEAD")
            # A stale origin/main behind HEAD must not be used.
            _run_git(repo, "update-ref", "refs/remotes/origin/main", base_rev)
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "merged")
            _run_git(repo, "checkout", "-q", "--detach", "HEAD")

            status = _run_status_script(repo)
            self.assertEqual(status["STABLE_GIT_BRANCH"], "HEAD")
            self.assertEqual(status["STABLE_GIT_UPSTREAM"], "unknown")
            self.assertEqual(status["STABLE_GIT_MERGE_BASE"], "unknown")
            self.assertEqual(status["STABLE_GIT_LOCAL_COMMIT_COUNT"], "0")
            self.assertEqual(status["STABLE_GIT_LOCAL_COMMITS"], "")

    def test_detached_head_with_origin_head_configured(self) -> None:
        """Verifies detached HEAD uses origin/HEAD when it is configured."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "main")
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "base")
            base_rev = _run_git(repo, "rev-parse", "HEAD")
            _run_git(repo, "update-ref", "refs/remotes/origin/main", base_rev)
            _run_git(
                repo,
                "symbolic-ref",
                "refs/remotes/origin/HEAD",
                "refs/remotes/origin/main",
            )
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "pw_x: Local")
            _run_git(repo, "checkout", "-q", "--detach", "HEAD")

            status = _run_status_script(repo)
            self.assertEqual(status["STABLE_GIT_BRANCH"], "HEAD")
            self.assertEqual(status["STABLE_GIT_UPSTREAM"], "origin/main")
            self.assertEqual(status["STABLE_GIT_MERGE_BASE"], base_rev)
            self.assertEqual(status["STABLE_GIT_LOCAL_COMMIT_COUNT"], "1")
            self.assertIn("pw_x: Local", status["STABLE_GIT_LOCAL_COMMITS"])

    def test_dangling_origin_head_falls_back_to_origin_main(self) -> None:
        """Verifies a dangling origin/HEAD falls back to origin/main."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "work")
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "base")
            base_rev = _run_git(repo, "rev-parse", "HEAD")
            _run_git(repo, "update-ref", "refs/remotes/origin/main", base_rev)
            _run_git(
                repo,
                "symbolic-ref",
                "refs/remotes/origin/HEAD",
                "refs/remotes/origin/stale_deleted_branch",
            )
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "local")

            status = _run_status_script(repo)
            self.assertEqual(status["STABLE_GIT_UPSTREAM"], "origin/main")
            self.assertEqual(status["STABLE_GIT_MERGE_BASE"], base_rev)
            self.assertEqual(status["STABLE_GIT_LOCAL_COMMIT_COUNT"], "1")

    def test_corrupt_index_exits_with_error(self) -> None:
        """Verifies a corrupt .git/index causes the script to exit with 1."""
        script = _locate_script()
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "work")
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "base")

            # Corrupting .git/index makes `git diff-index` fail with rc > 1,
            # causing the script to exit with 1.
            (repo / ".git" / "index").write_bytes(b"corrupt")
            proc = subprocess.run(
                [str(script)],
                cwd=repo,
                env=_isolated_git_env(ceiling=repo.parent),
                check=False,
                capture_output=True,
                text=True,
            )
            self.assertEqual(proc.returncode, 1)

    def test_caps_local_commits_at_64_while_reporting_total_count(self) -> None:
        """Verifies local commit summaries cap at 64 while preserving count."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "stack")
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "base")
            base_rev = _run_git(repo, "rev-parse", "HEAD")
            _run_git(repo, "update-ref", "refs/remotes/origin/main", base_rev)

            for idx in range(70):
                _run_git(
                    repo,
                    "commit",
                    "-q",
                    "--allow-empty",
                    "-m",
                    f"pw_test: Commit {idx}",
                )

            status = _run_status_script(repo)
            self.assertEqual(status["STABLE_GIT_LOCAL_COMMIT_COUNT"], "70")
            entries = status["STABLE_GIT_LOCAL_COMMITS"].split("\t")
            self.assertEqual(len(entries), 64)
            self.assertIn("pw_test: Commit 69", entries[0])
            self.assertIn("pw_test: Commit 6", entries[-1])

    def test_stacked_local_branches_walk_to_remote_upstream(self) -> None:
        """Verifies local branch stacks resolve upstream to refs/remotes/*."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "part1")
            _run_git(
                repo,
                "remote",
                "add",
                "origin",
                "https://example.invalid/origin.git",
            )
            _run_git(
                repo,
                "remote",
                "add",
                "upstream",
                "https://example.invalid/upstream.git",
            )
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "root")
            root_rev = _run_git(repo, "rev-parse", "HEAD")
            # Populate origin/main at an older commit so falling back to
            # origin/main instead of walking @{u} would fail assertions.
            _run_git(repo, "update-ref", "refs/remotes/origin/main", root_rev)

            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "release")
            base_rev = _run_git(repo, "rev-parse", "HEAD")
            _run_git(
                repo, "update-ref", "refs/remotes/upstream/release", base_rev
            )
            _run_git(
                repo, "branch", "--set-upstream-to=upstream/release", "part1"
            )
            _run_git(
                repo, "commit", "-q", "--allow-empty", "-m", "pw_a: Part 1"
            )

            _run_git(repo, "checkout", "-q", "-b", "part2", "--track", "part1")
            _run_git(
                repo, "commit", "-q", "--allow-empty", "-m", "pw_b: Part 2"
            )

            _run_git(repo, "checkout", "-q", "-b", "part3", "--track", "part2")
            _run_git(
                repo, "commit", "-q", "--allow-empty", "-m", "pw_c: Part 3"
            )

            status = _run_status_script(repo)
            self.assertEqual(status["STABLE_GIT_BRANCH"], "part3")
            self.assertEqual(status["STABLE_GIT_UPSTREAM"], "upstream/release")
            self.assertEqual(status["STABLE_GIT_MERGE_BASE"], base_rev)
            self.assertEqual(status["STABLE_GIT_LOCAL_COMMIT_COUNT"], "3")
            entries = status["STABLE_GIT_LOCAL_COMMITS"].split("\t")
            self.assertEqual(len(entries), 3)
            self.assertIn("pw_c: Part 3", entries[0])
            self.assertIn("pw_b: Part 2", entries[1])
            self.assertIn("pw_a: Part 1", entries[2])

    def test_self_tracking_branch_cycle_falls_back(self) -> None:
        """Verifies a self-tracking branch breaks the cycle and falls back."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "loop")
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "base")
            base_rev = _run_git(repo, "rev-parse", "HEAD")
            _run_git(repo, "update-ref", "refs/remotes/origin/main", base_rev)
            _run_git(repo, "config", "branch.loop.remote", ".")
            _run_git(repo, "config", "branch.loop.merge", "refs/heads/loop")
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "local")

            status = _run_status_script(repo)
            self.assertEqual(status["STABLE_GIT_UPSTREAM"], "origin/main")
            self.assertEqual(status["STABLE_GIT_MERGE_BASE"], base_rev)
            self.assertEqual(status["STABLE_GIT_LOCAL_COMMIT_COUNT"], "1")

    def test_mutual_tracking_branch_cycle_hits_hop_limit_and_falls_back(
        self,
    ) -> None:
        """Verifies a multi-branch tracking cycle terminates and falls back."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "branch_a")
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "base")
            base_rev = _run_git(repo, "rev-parse", "HEAD")
            _run_git(repo, "update-ref", "refs/remotes/origin/main", base_rev)
            _run_git(repo, "branch", "branch_b")
            _run_git(repo, "config", "branch.branch_a.remote", ".")
            _run_git(
                repo, "config", "branch.branch_a.merge", "refs/heads/branch_b"
            )
            _run_git(repo, "config", "branch.branch_b.remote", ".")
            _run_git(
                repo, "config", "branch.branch_b.merge", "refs/heads/branch_a"
            )
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "local")

            status = _run_status_script(repo)
            self.assertEqual(status["STABLE_GIT_UPSTREAM"], "origin/main")
            self.assertEqual(status["STABLE_GIT_MERGE_BASE"], base_rev)
            self.assertEqual(status["STABLE_GIT_LOCAL_COMMIT_COUNT"], "1")

    def test_non_commit_remote_tracking_ref_falls_back(self) -> None:
        """Verifies a non-commit remote-tracking ref falls back."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "feat")
            _run_git(
                repo,
                "remote",
                "add",
                "origin",
                "https://example.invalid/repo.git",
            )
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "base")
            base_rev = _run_git(repo, "rev-parse", "HEAD")
            _run_git(repo, "update-ref", "refs/remotes/origin/main", base_rev)

            # Point refs/remotes/origin/invalid at a blob so `feat@{u}` resolves
            # to a refs/remotes/* ref while `^{commit}` verification rejects it.
            blob_oid = subprocess.run(
                ["git", "hash-object", "-w", "--stdin"],
                cwd=repo,
                env=_isolated_git_env(ceiling=repo.parent),
                input="not a commit\n",
                check=True,
                capture_output=True,
                text=True,
            ).stdout.strip()
            _run_git(
                repo, "update-ref", "refs/remotes/origin/invalid", blob_oid
            )
            _run_git(repo, "config", "branch.feat.remote", "origin")
            _run_git(repo, "config", "branch.feat.merge", "refs/heads/invalid")
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "local")

            status = _run_status_script(repo)
            self.assertEqual(status["STABLE_GIT_UPSTREAM"], "origin/main")
            self.assertEqual(status["STABLE_GIT_MERGE_BASE"], base_rev)
            self.assertEqual(status["STABLE_GIT_LOCAL_COMMIT_COUNT"], "1")

    def test_no_remote_reports_unknown_upstream(self) -> None:
        """Verifies a local-only repo without remotes reports unknown."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "local_only")
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "init")

            no_remote = _run_status_script(repo)
            self.assertEqual(no_remote["STABLE_GIT_UPSTREAM"], "unknown")
            self.assertEqual(no_remote["STABLE_GIT_MERGE_BASE"], "unknown")
            self.assertEqual(no_remote["STABLE_GIT_LOCAL_COMMIT_COUNT"], "0")
            self.assertEqual(no_remote["STABLE_GIT_LOCAL_COMMITS"], "")

    def test_unrelated_history_reports_unknown_merge_base(self) -> None:
        """Verifies an orphan branch without a merge-base reports unknown."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "main")
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "init")
            origin_rev = _run_git(repo, "rev-parse", "HEAD")
            _run_git(repo, "update-ref", "refs/remotes/origin/main", origin_rev)
            _run_git(repo, "checkout", "-q", "--orphan", "unrelated")
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "orphan root")

            unrelated = _run_status_script(repo)
            self.assertEqual(unrelated["STABLE_GIT_UPSTREAM"], "origin/main")
            self.assertEqual(unrelated["STABLE_GIT_MERGE_BASE"], "unknown")
            self.assertEqual(unrelated["STABLE_GIT_LOCAL_COMMIT_COUNT"], "0")
            self.assertEqual(unrelated["STABLE_GIT_LOCAL_COMMITS"], "")

    def test_ignores_diff_merges_and_show_signature_git_config(self) -> None:
        """Verifies repo git config cannot inject diffs into commit list."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "main")
            _run_git(
                repo,
                "remote",
                "add",
                "origin",
                "https://example.invalid/repo.git",
            )
            _run_git(repo, "config", "log.diffMerges", "first-parent")
            _run_git(repo, "config", "log.showSignature", "true")

            tracked = repo / "file.txt"
            tracked.write_text("base\n", encoding="utf-8")
            _run_git(repo, "add", "file.txt")
            _run_git(repo, "commit", "-q", "-m", "base")
            base_rev = _run_git(repo, "rev-parse", "HEAD")
            _run_git(repo, "update-ref", "refs/remotes/origin/main", base_rev)

            _run_git(repo, "checkout", "-q", "-b", "side")
            tracked.write_text("side\n", encoding="utf-8")
            _run_git(
                repo,
                "commit",
                "-q",
                "-am",
                "pw_side: Side\rchange",
            )

            _run_git(repo, "checkout", "-q", "main")
            _run_git(repo, "branch", "--set-upstream-to=origin/main", "main")
            _run_git(
                repo,
                "merge",
                "-q",
                "--no-ff",
                "side",
                "-m",
                "pw_merge: Merge side",
            )

            status = _run_status_script(repo)
            self.assertEqual(status["STABLE_GIT_LOCAL_COMMIT_COUNT"], "2")
            entries = status["STABLE_GIT_LOCAL_COMMITS"].split("\t")
            self.assertEqual(len(entries), 2)
            self.assertIn("pw_merge: Merge side", entries[0])
            self.assertIn("pw_side: Side change", entries[1])

    def test_ambiguous_local_branch_named_like_remote_ref(self) -> None:
        """Verifies refs/heads/origin/main does not break upstream lookup."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "work")
            _run_git(
                repo,
                "remote",
                "add",
                "origin",
                "https://example.invalid/repo.git",
            )
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "base")
            base_rev = _run_git(repo, "rev-parse", "HEAD")
            _run_git(repo, "update-ref", "refs/remotes/origin/main", base_rev)
            _run_git(
                repo,
                "symbolic-ref",
                "refs/remotes/origin/HEAD",
                "refs/remotes/origin/main",
            )
            _run_git(repo, "branch", "--set-upstream-to=origin/main", "work")
            # Ambiguous local branch sharing the remote-tracking short name.
            _run_git(repo, "branch", "origin/main", base_rev)
            _run_git(
                repo, "commit", "-q", "--allow-empty", "-m", "pw_work: Local"
            )

            on_branch = _run_status_script(repo)
            self.assertEqual(on_branch["STABLE_GIT_UPSTREAM"], "origin/main")
            self.assertEqual(on_branch["STABLE_GIT_MERGE_BASE"], base_rev)
            self.assertEqual(on_branch["STABLE_GIT_LOCAL_COMMIT_COUNT"], "1")

            _run_git(repo, "checkout", "-q", "--detach", "HEAD")
            detached = _run_status_script(repo)
            self.assertEqual(detached["STABLE_GIT_UPSTREAM"], "origin/main")
            self.assertEqual(detached["STABLE_GIT_MERGE_BASE"], base_rev)
            self.assertEqual(detached["STABLE_GIT_LOCAL_COMMIT_COUNT"], "1")

    def test_legacy_default_remote_branch_fallback(self) -> None:
        """Verifies fallback when only legacy default remote ref exists."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "work")
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "base")
            base_rev = _run_git(repo, "rev-parse", "HEAD")
            # inclusive-language: disable
            legacy_ref = "refs/remotes/origin/master"
            expected_upstream = "origin/master"
            # inclusive-language: enable
            _run_git(repo, "update-ref", legacy_ref, base_rev)
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "pw_x: Local")

            status = _run_status_script(repo)
            self.assertEqual(status["STABLE_GIT_UPSTREAM"], expected_upstream)
            self.assertEqual(status["STABLE_GIT_MERGE_BASE"], base_rev)
            self.assertEqual(status["STABLE_GIT_LOCAL_COMMIT_COUNT"], "1")
            self.assertIn("pw_x: Local", status["STABLE_GIT_LOCAL_COMMITS"])

    def test_criss_cross_merge_excludes_commits_already_in_upstream(
        self,
    ) -> None:
        """Verifies criss-cross merges only list commits not in upstream."""
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _run_git(repo, "init", "-q", "-b", "main")
            _run_git(
                repo,
                "remote",
                "add",
                "origin",
                "https://example.invalid/repo.git",
            )
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "root")
            root_rev = _run_git(repo, "rev-parse", "HEAD")

            # Create two incomparable merge-bases A (on main) and B (on topic).
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "upstream_a")
            a_rev = _run_git(repo, "rev-parse", "HEAD")

            _run_git(repo, "checkout", "-q", "-b", "topic", root_rev)
            _run_git(repo, "commit", "-q", "--allow-empty", "-m", "upstream_b")
            b_rev = _run_git(repo, "rev-parse", "HEAD")

            # Upstream merges B into A; topic merges A into B, then adds 1 local
            # commit. Both A and B are merge-bases of upstream and topic, and
            # both upstream_a and upstream_b are already in origin/main.
            _run_git(repo, "checkout", "-q", "main")
            _run_git(
                repo, "merge", "-q", "--no-ff", b_rev, "-m", "upstream_merge"
            )
            upstream_tip = _run_git(repo, "rev-parse", "HEAD")
            _run_git(
                repo, "update-ref", "refs/remotes/origin/main", upstream_tip
            )

            _run_git(repo, "checkout", "-q", "topic")
            _run_git(repo, "branch", "--set-upstream-to=origin/main", "topic")
            _run_git(repo, "merge", "-q", "--no-ff", a_rev, "-m", "local_merge")
            _run_git(
                repo, "commit", "-q", "--allow-empty", "-m", "pw_topic: Local"
            )

            status = _run_status_script(repo)
            self.assertEqual(status["STABLE_GIT_UPSTREAM"], "origin/main")
            self.assertIn(status["STABLE_GIT_MERGE_BASE"], {a_rev, b_rev})
            self.assertEqual(status["STABLE_GIT_LOCAL_COMMIT_COUNT"], "2")
            entries = status["STABLE_GIT_LOCAL_COMMITS"].split("\t")
            self.assertEqual(len(entries), 2)
            self.assertIn("pw_topic: Local", entries[0])
            self.assertIn("local_merge", entries[1])
            self.assertNotIn("upstream_a", status["STABLE_GIT_LOCAL_COMMITS"])
            self.assertNotIn("upstream_b", status["STABLE_GIT_LOCAL_COMMITS"])


if __name__ == "__main__":
    unittest.main()
