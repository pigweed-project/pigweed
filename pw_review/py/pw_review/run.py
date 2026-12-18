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
"""On-disk review run directory layout and manifest state machine."""

from __future__ import annotations

from collections.abc import Mapping
from dataclasses import asdict, dataclass, fields, replace
from enum import Enum
import json
import os
from pathlib import Path
import shlex
import tempfile
from typing import Any

from pw_review import findings, plan, report, verifier
from pw_review.errors import ReviewerError
from pw_review.plan import ReviewPrompt

MANIFEST_SCHEMA_VERSION = 1


class RunPhase(str, Enum):
    """Lifecycle state recorded in `manifest.json`."""

    PLANNED = "planned"
    VERIFYING = "verifying"
    VERIFIED = "verified"
    COMPLETE = "complete"


@dataclass(frozen=True)
class VerificationState:
    """Pass-2 verification metadata recorded in `manifest.json`."""

    prompt_file: str
    patch_file: str | None
    response_file: str | None
    candidates: dict[str, str]

    def to_dict(self) -> dict[str, Any]:
        """Serializes verification state to a JSON-compatible dictionary."""
        return {
            "prompt_file": self.prompt_file,
            "patch_file": self.patch_file,
            "response_file": self.response_file,
            "candidates": dict(self.candidates),
        }

    @classmethod
    def from_dict(cls, data: Mapping[str, Any]) -> VerificationState:
        """Constructs `VerificationState` from decoded manifest JSON."""
        plan.reject_unknown_keys(
            data, frozenset(f.name for f in fields(cls)), "verification"
        )
        raw_candidates = data["candidates"]
        if not isinstance(raw_candidates, Mapping):
            raise TypeError("verification.candidates must be a mapping")
        candidates: dict[str, str] = {}
        for k, v in raw_candidates.items():
            if not isinstance(v, str) or not plan.is_safe_repo_path(v):
                raise ValueError(f"Unsafe verification candidate path: {v!r}")
            candidates[str(k)] = v
        return cls(
            prompt_file=str(data["prompt_file"]),
            patch_file=(
                str(data["patch_file"])
                if data.get("patch_file") is not None
                else None
            ),
            response_file=(
                str(data["response_file"])
                if data.get("response_file") is not None
                else None
            ),
            candidates=candidates,
        )


@dataclass(frozen=True)
class ReportState:
    """Metadata recorded in `manifest.json` once a final report is written."""

    verdict: report.ReviewVerdict
    json_file: str
    markdown_file: str

    def to_dict(self) -> dict[str, Any]:
        """Serializes report state to a JSON-compatible dictionary."""
        return {
            "verdict": self.verdict.value,
            "json_file": self.json_file,
            "markdown_file": self.markdown_file,
        }

    @classmethod
    def from_dict(cls, data: Mapping[str, Any]) -> ReportState:
        """Constructs `ReportState` from decoded manifest JSON."""
        plan.reject_unknown_keys(
            data, frozenset(f.name for f in fields(cls)), "report"
        )
        return cls(
            verdict=report.ReviewVerdict(data["verdict"]),
            json_file=str(data["json_file"]),
            markdown_file=str(data["markdown_file"]),
        )


def _validate_phase_invariants(
    phase: RunPhase,
    verification: VerificationState | None,
    report_state: ReportState | None,
) -> None:
    if phase == RunPhase.PLANNED:
        if verification is not None or report_state is not None:
            raise ValueError(
                "planned manifest must not include verification or report"
            )
    elif phase == RunPhase.VERIFYING:
        if (
            verification is None
            or verification.response_file is not None
            or report_state is not None
        ):
            raise ValueError(
                "verifying manifest requires pending verification and no report"
            )
    elif phase == RunPhase.VERIFIED:
        if (
            verification is None
            or verification.response_file is None
            or report_state is not None
        ):
            raise ValueError(
                "verified manifest requires completed verification and no "
                "report"
            )
    elif phase == RunPhase.COMPLETE:
        if report_state is None:
            raise ValueError("complete manifest requires report")
        if verification is not None and verification.response_file is None:
            raise ValueError(
                "complete manifest with verification requires response_file"
            )


@dataclass(frozen=True)
class RunManifest:
    """Authoritative state and plan snapshot stored in `manifest.json`."""

    phase: RunPhase
    plan: plan.ReviewPlan
    verification: VerificationState | None = None
    report: ReportState | None = None
    schema_version: int = MANIFEST_SCHEMA_VERSION

    def require_planned(self) -> None:
        """Raises `ReviewerError` if this manifest is not in `PLANNED`."""
        if self.phase == RunPhase.PLANNED:
            return
        if self.phase == RunPhase.COMPLETE:
            raise ReviewerError(
                "Review run is already complete; responses are frozen.",
                code="run_already_complete",
                hint="start a new review run via 'plan' to re-evaluate prompts",
            )
        raise ReviewerError(
            "Pass-2 verification has already started; responses are frozen.",
            code="verification_already_started",
            hint="start a new review run via 'plan' to re-evaluate prompts",
        )

    def require_prompt(self, prompt_id: str) -> ReviewPrompt:
        """Returns the planned `ReviewPrompt` for `prompt_id` or raises."""
        for prompt in self.plan.prompts:
            if prompt.prompt_id == prompt_id:
                return prompt
        if not self.plan.prompts:
            raise ReviewerError(
                f"Unknown --prompt-id '{prompt_id}'; "
                "no prompts were planned for this run.",
                code="unknown_prompt_id",
                hint="no responses are needed; run 'report' directly",
            )
        valid_ids = ", ".join(sorted(p.prompt_id for p in self.plan.prompts))
        raise ReviewerError(
            f"Unknown --prompt-id '{prompt_id}'.",
            code="unknown_prompt_id",
            hint=f"use one of: {valid_ids}",
        )

    def to_dict(self) -> dict[str, Any]:
        """Serializes this manifest into a JSON-compatible mapping."""
        return {
            "schema_version": self.schema_version,
            "phase": self.phase.value,
            "plan": asdict(self.plan),
            "verification": (
                self.verification.to_dict()
                if self.verification is not None
                else None
            ),
            "report": (
                self.report.to_dict() if self.report is not None else None
            ),
        }

    @classmethod
    def from_dict(cls, data: Mapping[str, Any]) -> RunManifest:
        """Constructs a `RunManifest` from decoded JSON data."""
        version = data.get("schema_version")
        if isinstance(version, bool) or version != MANIFEST_SCHEMA_VERSION:
            raise ReviewerError(
                f"Unsupported manifest schema_version: {version!r}",
                code="invalid_manifest",
                hint="start a new review run via 'plan'",
            )
        try:
            plan.reject_unknown_keys(
                data, frozenset(f.name for f in fields(cls)), "manifest"
            )
            phase = RunPhase(data["phase"])
            review_plan = plan.ReviewPlan.from_dict(data["plan"])
            raw_ver = data.get("verification")
            verification = (
                VerificationState.from_dict(raw_ver)
                if raw_ver is not None
                else None
            )
            raw_report = data.get("report")
            report_state = (
                ReportState.from_dict(raw_report)
                if raw_report is not None
                else None
            )
            _validate_phase_invariants(phase, verification, report_state)
        except (KeyError, TypeError, ValueError) as exc:
            raise ReviewerError(
                f"Invalid manifest data: {exc}",
                code="invalid_manifest",
                hint="start a new review run via 'plan'",
            ) from exc
        return cls(
            phase=phase,
            plan=review_plan,
            verification=verification,
            report=report_state,
            schema_version=version,
        )


def _json_default(obj: Any) -> str:
    if isinstance(obj, Path):
        return str(obj)
    raise TypeError(
        f"Object of type {type(obj).__name__} is not JSON serializable"
    )


def write_atomic(path: Path, text: str) -> None:
    """Atomically writes UTF-8 `text` to `path` via sibling temp + replace."""
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path: Path | None = None
    try:
        # `delete=False` keeps the file after closing so `os.replace` can move
        # it atomically (required on Windows and to survive `with` exit).
        with tempfile.NamedTemporaryFile(
            mode="w",
            encoding="utf-8",
            dir=path.parent,
            prefix=f".{path.name}.",
            suffix=".tmp",
            delete=False,
        ) as handle:
            tmp_path = Path(handle.name)
            handle.write(text)
        os.replace(tmp_path, path)
    except BaseException:
        # Because `delete=False` disables automatic cleanup on `with` exit,
        # remove any partial temp file on errors or KeyboardInterrupt before
        # re-raising.
        if tmp_path is not None:
            tmp_path.unlink(missing_ok=True)
        raise


class RunDir:
    """Single owner of run-directory paths and `manifest.json` transitions."""

    def __init__(self, root: Path) -> None:
        self.root = root

    @property
    def manifest_path(self) -> Path:
        """Path to `manifest.json`."""
        return self.root / "manifest.json"

    @property
    def target_patch_path(self) -> Path:
        """Path to `target.patch`."""
        return self.root / "target.patch"

    def prompt_path(self, prompt_id: str) -> Path:
        """Path to `<prompt_id>.prompt.md`."""
        return self.root / f"{prompt_id}.prompt.md"

    def prompt_patch_path(self, prompt_id: str) -> Path:
        """Path to `<prompt_id>.patch`."""
        return self.root / f"{prompt_id}.patch"

    def response_path(self, prompt_id: str) -> Path:
        """Path to `<prompt_id>.response.json`."""
        return self.root / f"{prompt_id}.response.json"

    @property
    def verifier_prompt_path(self) -> Path:
        """Path to `verifier.prompt.md`."""
        return self.root / "verifier.prompt.md"

    @property
    def verifier_patch_path(self) -> Path:
        """Path to `verifier.patch`."""
        return self.root / "verifier.patch"

    @property
    def verifier_response_path(self) -> Path:
        """Path to `verifier.response.json`."""
        return self.root / "verifier.response.json"

    @property
    def report_json_path(self) -> Path:
        """Path to `report.json`."""
        return self.root / "report.json"

    @property
    def report_md_path(self) -> Path:
        """Path to `report.md`."""
        return self.root / "report.md"

    def load_manifest(self) -> RunManifest:
        """Loads and validates `manifest.json` from this run directory."""
        try:
            raw_text = self.manifest_path.read_text(encoding="utf-8")
        except FileNotFoundError as exc:
            raise ReviewerError(
                f"Review manifest not found in {self.root}.",
                code="manifest_not_found",
                hint=(
                    f"run '{plan.reviewer_invocation()} plan "
                    f"--out-dir {shlex.quote(str(self.root))}' first or check "
                    "--out-dir"
                ),
            ) from exc
        try:
            raw = json.loads(raw_text)
        except json.JSONDecodeError as exc:
            raise ReviewerError(
                f"Corrupt manifest JSON in {self.manifest_path}: {exc}",
                code="invalid_manifest",
                hint="start a new review run via 'plan'",
            ) from exc
        if not isinstance(raw, Mapping):
            raise ReviewerError(
                f"Manifest root must be a JSON object: {self.manifest_path}",
                code="invalid_manifest",
                hint="start a new review run via 'plan'",
            )
        return RunManifest.from_dict(raw)

    def save_manifest(self, manifest: RunManifest) -> None:
        """Atomically commits `manifest` to `manifest.json`."""
        write_atomic(
            self.manifest_path,
            json.dumps(
                manifest.to_dict(),
                indent=2,
                default=_json_default,
                allow_nan=False,
            )
            + "\n",
        )

    @classmethod
    def create(
        cls,
        root: Path,
        review_plan: plan.ReviewPlan,
        *,
        diff_text: str | None = None,
    ) -> tuple[RunDir, RunManifest]:
        """Initializes a fresh run directory and commits `PLANNED` state.

        Refuses to overwrite an existing `manifest.json`. Writes `target.patch`
        (when `diff_text` is provided) and all prompt artifacts before
        atomically committing `manifest.json`.
        """
        run_dir = cls(root)
        if run_dir.manifest_path.exists():
            raise ReviewerError(
                f"Review manifest already exists: {run_dir.manifest_path}",
                code="manifest_already_exists",
                hint=(
                    "pass a fresh --out-dir or omit --out-dir to auto-create "
                    "one"
                ),
            )
        root.mkdir(parents=True, exist_ok=True)
        if diff_text is not None:
            write_atomic(run_dir.target_patch_path, diff_text)

        for prompt in review_plan.prompts:
            suite_patch_path = run_dir.prompt_patch_path(prompt.prompt_id)
            rendered = plan.render_prompt_markdown(
                prompt,
                rules_by_id=review_plan.rules_by_id,
                files_by_path=review_plan.files_by_path,
                commit_message=review_plan.commit_message,
                repo_root=review_plan.repo_root,
                patch_path=suite_patch_path,
            )
            if rendered.uses_patch_file:
                write_atomic(suite_patch_path, rendered.patch_text + "\n")
            write_atomic(
                run_dir.prompt_path(prompt.prompt_id), rendered.markdown
            )

        manifest = RunManifest(phase=RunPhase.PLANNED, plan=review_plan)
        run_dir.save_manifest(manifest)
        return run_dir, manifest

    def require_verifiable(self, manifest: RunManifest) -> VerificationState:
        """Returns `VerificationState` if `verify` is allowed in this phase."""
        if manifest.phase == RunPhase.COMPLETE:
            raise ReviewerError(
                "Review run is already complete; verdicts are frozen.",
                code="run_already_complete",
                hint="start a new review run via 'plan' to re-evaluate prompts",
            )
        if (
            manifest.phase not in (RunPhase.VERIFYING, RunPhase.VERIFIED)
            or manifest.verification is None
        ):
            raise ReviewerError(
                f"Verifier prompt not found in {self.root}.",
                code="verifier_prompt_not_found",
                hint=(
                    f"run '{plan.reviewer_invocation()} report "
                    f"--out-dir {shlex.quote(str(self.root))}' first or check "
                    "--out-dir"
                ),
            )
        return manifest.verification

    def record_response(
        self,
        prompt_id: str,
        evaluations: Mapping[str, findings.RuleEvaluation],
    ) -> RunManifest:
        """Validates and atomically writes `<prompt_id>.response.json`.

        Reads `manifest.json` without mutating it so parallel subagents can
        record independent prompt responses concurrently during `PLANNED`.
        """
        manifest = self.load_manifest()
        manifest.require_planned()
        manifest.require_prompt(prompt_id)
        json_text = findings.serialize_response_text(evaluations)
        write_atomic(self.response_path(prompt_id), json_text)
        return manifest

    def record_verdicts(
        self, raw_verdicts: Mapping[str, verifier.VerifierVerdict]
    ) -> dict[str, verifier.VerifierVerdict]:
        """Validates verdicts, writes `verifier.response.json`, commits state.

        Validates directly against `manifest.verification.candidates` without
        reloading Pass-1 responses. Allowed in `VERIFYING` and `VERIFIED`
        (allowing verifier retries before final `report`).
        """
        manifest = self.load_manifest()
        ver_state = self.require_verifiable(manifest)
        verdicts = verifier.validate_and_build_verdicts(
            raw_verdicts,
            candidate_files=ver_state.candidates,
            files_by_path=manifest.plan.files_by_path,
        )
        json_text = verifier.serialize_verifier_text(verdicts)
        write_atomic(self.verifier_response_path, json_text)
        updated = replace(
            manifest,
            phase=RunPhase.VERIFIED,
            verification=replace(
                ver_state, response_file=self.verifier_response_path.name
            ),
        )
        self.save_manifest(updated)
        return verdicts

    def load_responses(
        self, review_plan: plan.ReviewPlan
    ) -> dict[str, dict[str, findings.RuleEvaluation]]:
        """Loads recorded `<prompt_id>.response.json` files for a plan."""
        responses: dict[str, dict[str, findings.RuleEvaluation]] = {}
        for prompt in review_plan.prompts:
            path = self.response_path(prompt.prompt_id)
            try:
                raw_text = path.read_text(encoding="utf-8")
            except FileNotFoundError:
                # Missing prompt responses are flagged as MISSING_RESPONSE by
                # `audit_checklist`.
                continue
            try:
                parsed = findings.parse_response_from_text(raw_text)
            except ValueError as err:
                raise ValueError(f"{path}: {err}") from err
            allowed_rules = frozenset(
                (*prompt.rule_ids, *prompt.pruned_rule_ids)
            )
            if unknown := sorted(set(parsed) - allowed_rules):
                raise ValueError(
                    f"{path}: Unknown rule_id(s) for prompt "
                    f"'{prompt.prompt_id}': {', '.join(unknown)}"
                )
            responses[prompt.prompt_id] = parsed
        return responses

    def load_verdicts(self) -> dict[str, verifier.VerifierVerdict]:
        """Loads and validates `verifier.response.json` from this run dir."""
        path = self.verifier_response_path
        try:
            return verifier.parse_verifier_from_text(
                path.read_text(encoding="utf-8")
            )
        except ValueError as err:
            raise ValueError(f"{path}: {err}") from err

    def _commit_terminal_report(
        self, manifest: RunManifest, review_report: report.ReviewReport
    ) -> report.ReviewReport:
        write_atomic(
            self.report_json_path,
            json.dumps(
                asdict(review_report),
                indent=2,
                default=_json_default,
                allow_nan=False,
            )
            + "\n",
        )
        write_atomic(
            self.report_md_path,
            report.render_report_markdown(review_report, show_all=True),
        )
        updated = replace(
            manifest,
            phase=RunPhase.COMPLETE,
            report=ReportState(
                verdict=review_report.verdict,
                json_file=self.report_json_path.name,
                markdown_file=self.report_md_path.name,
            ),
        )
        self.save_manifest(updated)
        return review_report

    def _enter_verifying(
        self,
        manifest: RunManifest,
        review_report: report.ReviewReport,
        verifiable: list[findings.Finding],
    ) -> report.ReviewReport:
        candidate_file_set = {f.file for f in verifiable}
        scoped_files = {
            path: file_diff
            for path, file_diff in manifest.plan.files_by_path.items()
            if path in candidate_file_set
        }
        rendered = verifier.render_verifier_prompt(
            verifiable,
            manifest.plan.rules_by_id,
            scoped_files,
            repo_root=manifest.plan.repo_root,
            commit_message=manifest.plan.commit_message,
            base_ref=manifest.plan.base_ref,
            patch_path=self.verifier_patch_path,
        )
        if rendered.uses_patch_file:
            write_atomic(self.verifier_patch_path, rendered.patch_text + "\n")
        write_atomic(self.verifier_prompt_path, rendered.markdown)
        updated = replace(
            manifest,
            phase=RunPhase.VERIFYING,
            verification=VerificationState(
                prompt_file=self.verifier_prompt_path.name,
                patch_file=(
                    self.verifier_patch_path.name
                    if rendered.uses_patch_file
                    else None
                ),
                response_file=None,
                candidates={f.id: f.file for f in verifiable},
            ),
        )
        self.save_manifest(updated)
        return replace(
            review_report,
            verdict=report.ReviewVerdict.PENDING_VERIFICATION,
            pending_verifier_prompt=self.verifier_prompt_path,
        )

    def evaluate_report(self) -> report.ReviewReport:
        """Evaluates responses and advances the run state machine.

        - `PLANNED` (incomplete): returns `INCOMPLETE_CHECKLIST` with no writes.
        - `PLANNED` (complete, >0 `FIX_NOW`): writes `verifier.prompt.md`,
          commits `VERIFYING`, and returns `PENDING_VERIFICATION`.
        - `PLANNED` (complete, 0 `FIX_NOW`): writes `report.json` and
          `report.md`, commits `COMPLETE`.
        - `VERIFYING`: idempotently returns `PENDING_VERIFICATION`.
        - `VERIFIED`: applies recorded verdicts, writes `report.json` and
          `report.md`, commits `COMPLETE`.
        - `COMPLETE`: reassembles the finalized report read-only.
        """
        manifest = self.load_manifest()
        responses = self.load_responses(manifest.plan)

        if manifest.phase == RunPhase.COMPLETE:
            verdicts = (
                self.load_verdicts()
                if manifest.verification is not None
                else None
            )
            return report.create_review_report(
                manifest.plan, responses, verifier_verdicts=verdicts
            )

        if manifest.phase == RunPhase.VERIFYING:
            pass1 = report.create_review_report(manifest.plan, responses)
            if pass1.verdict == report.ReviewVerdict.INCOMPLETE_CHECKLIST:
                raise ReviewerError(
                    "Pass-1 responses are incomplete while in VERIFYING phase.",
                    code="incomplete_responses",
                    hint="start a new review run via 'plan'",
                )
            return replace(
                pass1,
                verdict=report.ReviewVerdict.PENDING_VERIFICATION,
                pending_verifier_prompt=self.verifier_prompt_path,
            )

        if manifest.phase == RunPhase.VERIFIED:
            verdicts = self.load_verdicts()
            final_report = report.create_review_report(
                manifest.plan, responses, verifier_verdicts=verdicts
            )
            if (
                final_report.verdict
                == report.ReviewVerdict.INCOMPLETE_CHECKLIST
            ):
                raise ReviewerError(
                    "Pass-1 responses are incomplete while in VERIFIED phase.",
                    code="incomplete_responses",
                    hint="start a new review run via 'plan'",
                )
            return self._commit_terminal_report(manifest, final_report)

        # RunPhase.PLANNED
        pass1 = report.create_review_report(manifest.plan, responses)
        if pass1.verdict == report.ReviewVerdict.INCOMPLETE_CHECKLIST:
            return pass1
        verifiable = [
            f
            for f in pass1.findings
            if f.disposition == findings.Disposition.FIX_NOW
        ]
        if verifiable:
            return self._enter_verifying(manifest, pass1, verifiable)
        return self._commit_terminal_report(manifest, pass1)
