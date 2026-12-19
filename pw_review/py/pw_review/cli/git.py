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
"""Git subprocess helpers for repository discovery and diff extraction."""

from __future__ import annotations

from collections.abc import Sequence
from dataclasses import dataclass
import functools
import os
from pathlib import Path
import subprocess

from pw_review.errors import ReviewerError

DEFAULT_GIT_BASE_REF = "origin/main"
_GIT_TIMEOUT_SECONDS = 30


@dataclass(frozen=True)
class GitDiffResult:
    """Diff text, resolved base ref, and warnings from git discovery."""

    diff_text: str
    base_ref: str
    warnings: tuple[str, ...] = ()
    has_commits_ahead: bool = True


def _git_env() -> dict[str, str]:
    env = dict(os.environ)
    env.update(
        {
            "GIT_OPTIONAL_LOCKS": "0",
            "GIT_CONFIG_NOSYSTEM": "1",
            "GIT_CONFIG_COUNT": "2",
            "GIT_CONFIG_KEY_0": "core.fsmonitor",
            "GIT_CONFIG_VALUE_0": "false",
            "GIT_CONFIG_KEY_1": "gc.auto",
            "GIT_CONFIG_VALUE_1": "0",
        }
    )
    return env


@functools.lru_cache(maxsize=1)
def find_repo_root() -> Path:
    """Returns the enclosing Git repository root (cached)."""
    try:
        proc = subprocess.run(
            ["git", "rev-parse", "--show-toplevel"],
            check=True,
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=_GIT_TIMEOUT_SECONDS,
            env=_git_env(),
        )
    except subprocess.TimeoutExpired as exc:
        raise ReviewerError(
            "git command timed out while locating repository root.",
            code="git_timeout",
            hint="check repository locks or pass --repo-root <path>",
        ) from exc
    except FileNotFoundError as exc:
        raise ReviewerError(
            "git executable not found on PATH.",
            code="git_diff_failed",
            hint="install git or pass --repo-root <path>",
        ) from exc
    except subprocess.CalledProcessError as exc:
        stderr = (exc.stderr or "").strip()
        if "not a git repository" in stderr.lower():
            raise ReviewerError(
                "Not inside a Git repository; pass --repo-root.",
                code="not_a_git_repo",
                hint=(
                    "run from inside a Git checkout or pass --repo-root <path>"
                ),
            ) from exc
        detail = f": {stderr}" if stderr else ""
        raise ReviewerError(
            f"Failed to locate Git repository root{detail}",
            code="git_diff_failed",
            hint="verify Git repository permissions or pass --repo-root <path>",
        ) from exc
    return Path(proc.stdout.strip())


def run_git(
    repo_root: Path, git_args: Sequence[str]
) -> subprocess.CompletedProcess[str]:
    """Runs a git command in `repo_root` with timeout and error translation."""
    try:
        return subprocess.run(
            ["git", "-C", str(repo_root), *git_args],
            check=True,
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=_GIT_TIMEOUT_SECONDS,
            env=_git_env(),
        )
    except UnicodeDecodeError as exc:
        raise ReviewerError(
            f"git {' '.join(git_args)} produced non-UTF-8 output: {exc}",
            code="git_diff_failed",
            hint="check non-UTF-8 files or pass a UTF-8 --patch-file",
        ) from exc
    except subprocess.TimeoutExpired as exc:
        raise ReviewerError(
            f"git {' '.join(git_args)} timed out after "
            f"{_GIT_TIMEOUT_SECONDS}s.",
            code="git_timeout",
            hint="check repository locks or pass --patch-file",
        ) from exc
    except FileNotFoundError as exc:
        raise ReviewerError(
            "git executable not found on PATH.",
            code="git_diff_failed",
            hint="install git or pass --patch-file <path>",
        ) from exc


def _ref_exists(repo_root: Path, ref: str) -> bool:
    try:
        run_git(repo_root, ["rev-parse", "--verify", "--quiet", ref])
    except subprocess.CalledProcessError:
        return False
    return True


def _resolve_merge_base(
    repo_root: Path, base_ref: str | None, warnings: list[str]
) -> tuple[str, str]:
    if base_ref is not None and (not base_ref or base_ref.startswith("-")):
        raise ReviewerError(
            f"Invalid base ref {base_ref!r}.",
            code="invalid_base_ref",
            hint="pass a branch, tag, or commit revision not starting with '-'",
        )
    # Only fall back to HEAD~1 when --base-ref was omitted and origin/main does
    # not exist; if origin/main exists (or --base-ref was passed), fail loudly.
    if base_ref is None:
        if _ref_exists(repo_root, DEFAULT_GIT_BASE_REF):
            target_ref = DEFAULT_GIT_BASE_REF
        else:
            target_ref = "HEAD~1"
            warnings.append(
                f"base ref '{DEFAULT_GIT_BASE_REF}' not found; "
                "fell back to HEAD~1"
            )
    else:
        target_ref = base_ref

    try:
        merge_base = run_git(
            repo_root, ["merge-base", target_ref, "HEAD"]
        ).stdout.strip()
    except subprocess.CalledProcessError as err:
        stderr = (err.stderr or "").strip()
        detail = f": {stderr}" if stderr else ""
        if base_ref is None and target_ref == "HEAD~1":
            raise ReviewerError(
                f"Failed to resolve git base ref '{DEFAULT_GIT_BASE_REF}' or "
                f"fallback 'HEAD~1' in {repo_root}{detail}",
                code="git_diff_failed",
                hint="pass --base-ref <valid-ref> or --patch-file <path>",
            ) from err
        raise ReviewerError(
            f"Failed to resolve git base ref '{target_ref}' in "
            f"{repo_root}{detail}",
            code="git_diff_failed",
            hint="pass --base-ref <valid-ref> or --patch-file <path>",
        ) from err
    return merge_base, target_ref


def discover_git_diff(repo_root: Path, base_ref: str | None) -> GitDiffResult:
    """Computes the unified diff for `repo_root` against `base_ref`."""
    warnings: list[str] = []
    merge_base, resolved_base_ref = _resolve_merge_base(
        repo_root, base_ref, warnings
    )
    try:
        status_out = run_git(repo_root, ["status", "--porcelain"]).stdout
    except subprocess.CalledProcessError as err:
        raise ReviewerError(
            f"Failed to inspect git status in {repo_root}: "
            f"{err.stderr.strip()}",
            code="git_diff_failed",
            hint="verify the repository state or pass --patch-file <path>",
        ) from err

    status_lines = status_out.splitlines()
    untracked = [line[3:] for line in status_lines if line.startswith("?? ")]
    if untracked:
        warnings.append(
            f"untracked files excluded: {', '.join(untracked)}; "
            "run 'git add -N' to include"
        )
    has_tracked_dirty = any(
        line and not line.startswith(("?? ", "!! ")) for line in status_lines
    )
    diff_spec = merge_base if has_tracked_dirty else f"{merge_base}...HEAD"
    try:
        diff_text = run_git(
            repo_root,
            [
                "-c",
                "core.quotepath=false",
                "diff",
                "--no-ext-diff",
                "--src-prefix=a/",
                "--dst-prefix=b/",
                diff_spec,
            ],
        ).stdout
    except subprocess.CalledProcessError as err:
        raise ReviewerError(
            f"Failed to generate git diff for '{diff_spec}': "
            f"{err.stderr.strip()}",
            code="git_diff_failed",
            hint="pass --base-ref <valid-ref> or --patch-file <path>",
        ) from err

    if not diff_text.strip():
        untracked_str = ", ".join(untracked)
        untracked_hint = (
            f"untracked files excluded ({untracked_str}); "
            "run 'git add -N <path>' or "
            if untracked
            else ""
        )
        raise ReviewerError(
            f"No diff changes found against '{resolved_base_ref}'.",
            code="empty_diff",
            hint=(
                f"{untracked_hint}stage or commit changes, adjust "
                "--base-ref, or pass --patch-file <path>"
            ),
        )
    head_sha = run_git(repo_root, ["rev-parse", "HEAD"]).stdout.strip()
    return GitDiffResult(
        diff_text=diff_text,
        base_ref=resolved_base_ref,
        warnings=tuple(warnings),
        has_commits_ahead=(head_sha != merge_base),
    )


def read_head_commit_message(repo_root: Path) -> str:
    """Returns the full commit message of `HEAD` in `repo_root`."""
    return run_git(repo_root, ["log", "-1", "--format=%B", "HEAD"]).stdout
