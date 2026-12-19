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
"""Typed CLI subcommand result records and handlers."""

from __future__ import annotations

import argparse
from collections.abc import Callable, Mapping
from dataclasses import dataclass
import functools
from pathlib import Path
import shutil
import sys
import tempfile
from typing import TypeVar

import yaml

from pw_review import diff, findings, plan, report, run, suite, verifier
from pw_review.cli import git
from pw_review.errors import ReviewerError

_ParsedT = TypeVar("_ParsedT")


@dataclass(frozen=True)
class PlanResult:
    """Result returned by the `plan` subcommand."""

    run_dir: run.RunDir
    plan: plan.ReviewPlan
    warnings: tuple[str, ...] = ()


@dataclass(frozen=True)
class RespondResult:
    """Result returned by the `respond` subcommand."""

    run_dir: run.RunDir
    prompt_id: str
    rules_evaluated: int
    findings: int
    warnings: tuple[str, ...] = ()


@dataclass(frozen=True)
class VerifyResult:
    """Result returned by the `verify` subcommand."""

    run_dir: run.RunDir
    verdicts: int
    counts: Mapping[verifier.VerifierDecision, int]
    warnings: tuple[str, ...] = ()


@dataclass(frozen=True)
class ReportResult:
    """Result returned by the `report` subcommand."""

    run_dir: run.RunDir
    report: report.ReviewReport
    warnings: tuple[str, ...] = ()


@dataclass(frozen=True)
class LintResult:
    """Result returned by the `lint` subcommand."""

    suites: tuple[str, ...]
    suite_count: int
    rule_count: int
    warnings: tuple[str, ...] = ()


CommandResult = (
    PlanResult | RespondResult | VerifyResult | ReportResult | LintResult
)


def _read_text_file(
    path: Path, *, missing_msg: str, code: str, hint: str
) -> str:
    try:
        return path.read_text(encoding="utf-8")
    except FileNotFoundError as exc:
        raise ReviewerError(
            missing_msg.format(path=path), code=code, hint=hint
        ) from exc


def _read_structured_input(
    input_arg: str, parser: Callable[[str], _ParsedT]
) -> _ParsedT:
    if input_arg == "-":
        if sys.stdin.isatty():
            raise ReviewerError(
                "Refusing to read structured input from an interactive "
                "terminal.",
                code="empty_stdin",
                hint=(
                    "pipe YAML via stdin (e.g. <<'EOF') or pass --input <path>"
                ),
            )
        raw_text = sys.stdin.read()
    else:
        raw_text = _read_text_file(
            Path(input_arg),
            missing_msg="Input file not found: {path}",
            code="input_not_found",
            hint="verify --input path exists or pass '-' for stdin",
        )
    try:
        return parser(raw_text)
    except ReviewerError:
        raise
    except ValueError as exc:
        is_yaml = isinstance(exc.__cause__, yaml.YAMLError)
        raise ReviewerError(
            str(exc),
            code="invalid_yaml" if is_yaml else "invalid_input",
            hint=(
                "quote ': ' strings or use `suggestion: |` blocks"
                if is_yaml
                else "check required fields and keys in --input payload"
            ),
        ) from exc


def _resolve_repo_root(repo_root: Path | None) -> Path:
    if repo_root is None:
        return git.find_repo_root()
    if not repo_root.is_dir():
        raise ReviewerError(
            f"Repository root directory not found: {repo_root}",
            code="repo_root_not_found",
            hint="verify --repo-root points to an existing directory",
        )
    return repo_root


def cmd_plan(args: argparse.Namespace) -> PlanResult:
    """Plans review prompts and initializes a fresh run directory."""
    repo_root = _resolve_repo_root(args.repo_root)
    warnings: list[str] = []
    resolved_base_ref = (
        args.base_ref if args.base_ref is not None else git.DEFAULT_GIT_BASE_REF
    )
    has_commits_ahead = False

    if args.patch_file is not None:
        diff_text = _read_text_file(
            args.patch_file,
            missing_msg="Patch file not found: {path}",
            code="patch_not_found",
            hint="verify --patch-file exists or omit it to diff Git HEAD",
        )
    else:
        git_diff = git.discover_git_diff(repo_root, args.base_ref)
        diff_text = git_diff.diff_text
        resolved_base_ref = git_diff.base_ref
        warnings.extend(git_diff.warnings)
        has_commits_ahead = git_diff.has_commits_ahead

    if args.commit_message_file is not None:
        commit_message = _read_text_file(
            args.commit_message_file,
            missing_msg="Commit message file not found: {path}",
            code="file_not_found",
            hint="verify --commit-message-file exists or omit it",
        )
    elif has_commits_ahead:
        commit_message = git.read_head_commit_message(repo_root)
    else:
        commit_message = ""

    file_diffs = diff.parse_unified_diff(diff_text)
    suite_paths = plan.discover_suite_paths(repo_root, file_diffs)
    if not suite_paths:
        suites_dir = repo_root / suite.GLOBAL_SUITES_REL_DIR
        warnings.append(f"no review suites found under {suites_dir}")
    suites = suite.load_suite_catalog(suite_paths, repo_root=repo_root)

    created_tmp = args.out_dir is None
    out_dir = (
        args.out_dir
        if not created_tmp
        else Path(tempfile.mkdtemp(prefix="pw-review-"))
    )
    try:
        run_dir = run.RunDir(out_dir)
        same_patch_path = (
            not created_tmp
            and args.patch_file is not None
            and args.patch_file.resolve() == run_dir.target_patch_path.resolve()
        )
        review_plan = plan.create_review_plan(
            suites=suites,
            diff_text=diff_text,
            commit_message=commit_message,
            repo_root=repo_root,
            base_ref=resolved_base_ref,
            patch_path=run_dir.target_patch_path,
            file_diffs=file_diffs,
        )
        run_dir, _ = run.RunDir.create(
            out_dir,
            review_plan,
            diff_text=None if same_patch_path else diff_text,
        )
    except BaseException:
        # Clean up auto-created temp dir before re-raising; ignore cleanup
        # errors so the original exception is preserved.
        if created_tmp:
            shutil.rmtree(out_dir, ignore_errors=True)
        raise
    return PlanResult(
        run_dir=run_dir, plan=review_plan, warnings=tuple(warnings)
    )


def cmd_respond(args: argparse.Namespace) -> RespondResult:
    """Validates and writes a prompt response in `PLANNED` state."""
    run_dir = run.RunDir(args.out_dir)
    manifest = run_dir.load_manifest()
    manifest.require_planned()
    prompt = manifest.require_prompt(args.prompt_id)

    risk_by_rule: dict[str, findings.RiskEntry] = {}
    findings_by_rule: dict[str, list[findings.RawFinding]] = {}
    if args.input is not None:
        if args.pass_all:
            raise ReviewerError(
                "--input cannot be combined with --pass.",
                code="conflicting_flags",
                hint="pass either --input <path|-> or --pass",
            )
        risk_by_rule, findings_by_rule = _read_structured_input(
            args.input,
            functools.partial(
                findings.parse_respond_input,
                prompt_id=prompt.prompt_id,
                rule_ids=prompt.rule_ids,
                pruned_rule_ids=prompt.pruned_rule_ids,
                files_by_path=manifest.plan.files_by_path,
            ),
        )
    elif not args.pass_all:
        raise ReviewerError(
            "respond requires --pass or --input.",
            code="missing_arguments",
            hint="pass --pass when all rules pass, or --input - for YAML",
        )

    evaluations = findings.build_rule_evaluations(
        prompt.rule_ids,
        manifest.plan.rules_by_id,
        risk_by_rule,
        findings_by_rule,
    )
    run_dir.record_response(prompt.prompt_id, evaluations)
    return RespondResult(
        run_dir=run_dir,
        prompt_id=prompt.prompt_id,
        rules_evaluated=len(evaluations),
        findings=sum(len(v) for v in findings_by_rule.values()),
    )


def cmd_verify(args: argparse.Namespace) -> VerifyResult:
    """Validates and records Pass-2 finding verifier verdicts."""
    run_dir = run.RunDir(args.out_dir)
    manifest = run_dir.load_manifest()
    run_dir.require_verifiable(manifest)
    raw_verdicts = _read_structured_input(
        args.input, verifier.parse_verify_input
    )
    verdicts = run_dir.record_verdicts(raw_verdicts)
    counts = {
        dec: sum(1 for v in verdicts.values() if v.decision == dec)
        for dec in verifier.VerifierDecision
    }
    return VerifyResult(run_dir=run_dir, verdicts=len(verdicts), counts=counts)


def cmd_report(args: argparse.Namespace) -> ReportResult:
    """Evaluates recorded responses and builds the review report."""
    run_dir = run.RunDir(args.out_dir)
    review_report = run_dir.evaluate_report()
    return ReportResult(run_dir=run_dir, report=review_report)


def cmd_lint(args: argparse.Namespace) -> LintResult:
    """Validates one or more review suite YAML files."""
    repo_root = _resolve_repo_root(args.repo_root)
    suites = suite.load_suite_catalog(args.paths, repo_root=repo_root)
    return LintResult(
        suites=tuple(s.suite_id for s in suites),
        suite_count=len(suites),
        rule_count=sum(len(s.rules) for s in suites),
    )
