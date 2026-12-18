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

from pw_review import findings, plan, report
from pw_review.errors import ReviewerError
from pw_review.plan import ReviewPrompt

MANIFEST_SCHEMA_VERSION = 1


class RunPhase(str, Enum):
    """Lifecycle state recorded in `manifest.json`."""

    PLANNED = "planned"
    COMPLETE = "complete"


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


@dataclass(frozen=True)
class RunManifest:
    """Authoritative state and plan snapshot stored in `manifest.json`."""

    phase: RunPhase
    plan: plan.ReviewPlan
    report: ReportState | None = None
    schema_version: int = MANIFEST_SCHEMA_VERSION

    def require_planned(self) -> None:
        """Raises `ReviewerError` if this manifest is not in `PLANNED`."""
        if self.phase != RunPhase.PLANNED:
            raise ReviewerError(
                "Review run is already complete; responses are frozen.",
                code="run_already_complete",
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
            raw_report = data.get("report")
            report_state = (
                ReportState.from_dict(raw_report)
                if raw_report is not None
                else None
            )
            if phase == RunPhase.PLANNED and report_state is not None:
                raise ValueError("planned manifest must not include report")
            if phase == RunPhase.COMPLETE and report_state is None:
                raise ValueError("complete manifest requires report")
        except (KeyError, TypeError, ValueError) as exc:
            raise ReviewerError(
                f"Invalid manifest data: {exc}",
                code="invalid_manifest",
                hint="start a new review run via 'plan'",
            ) from exc
        return cls(
            phase=phase,
            plan=review_plan,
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

    def evaluate_report(self) -> report.ReviewReport:
        """Evaluates responses and commits terminal report artifacts.

        - In `PLANNED` with missing responses: returns `INCOMPLETE_CHECKLIST`
          without writing `report.json` or `report.md` or advancing the phase.
        - In `PLANNED` with a complete checklist: writes `report.json` and
          `report.md`, then atomically commits `manifest.json` to `COMPLETE`.
        - In `COMPLETE`: reassembles the finalized report read-only without
          modifying files on disk.
        """
        manifest = self.load_manifest()
        responses = self.load_responses(manifest.plan)
        review_report = report.create_review_report(manifest.plan, responses)
        if manifest.phase == RunPhase.COMPLETE:
            return review_report
        if review_report.verdict == report.ReviewVerdict.INCOMPLETE_CHECKLIST:
            return review_report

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
