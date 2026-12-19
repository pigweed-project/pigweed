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
"""Pure second-stage verifier prompt rendering, validation, and application."""

from __future__ import annotations

from collections.abc import Mapping, Sequence
from dataclasses import dataclass, replace
from enum import Enum
import json
from pathlib import Path
import shlex
from typing import Any

from jsonschema import Draft202012Validator  # type: ignore[import-untyped]

from pw_review import findings as pw_findings
from pw_review import plan, validation
from pw_review.diff import FileDiff
from pw_review.errors import ReviewerError
from pw_review.findings import Disposition, Finding
from pw_review.suite import Rule, Severity


class VerifierDecision(str, Enum):
    """Verifier decision for a candidate `FIX_NOW` finding."""

    CONFIRMED = "CONFIRMED"
    REFUTED = "REFUTED"
    DUPLICATE = "DUPLICATE"
    HUMAN_DECISION = "HUMAN_DECISION"


def _verdicts_validator(
    *,
    decision: dict[str, Any],
    severity: dict[str, Any],
    anchor_line: dict[str, Any],
    min_properties: int | None = None,
) -> Draft202012Validator:  # type: ignore[valid-type]
    return Draft202012Validator(
        {
            "type": "object",
            "required": ["verdicts"],
            "additionalProperties": False,
            "properties": {
                "verdicts": validation.string_map_schema(
                    {
                        "type": "object",
                        "required": ["decision", "reason"],
                        "additionalProperties": False,
                        "properties": {
                            "decision": decision,
                            "reason": validation.NON_EMPTY_STR,
                            "severity": severity,
                            "anchor_line": anchor_line,
                        },
                    },
                    min_properties=min_properties,
                ),
            },
        }
    )


_VERIFIER_VALIDATOR = _verdicts_validator(
    decision={"type": "string", "enum": [d.value for d in VerifierDecision]},
    severity={"type": "string", "enum": [s.value for s in Severity]},
    anchor_line={"type": "integer", "minimum": 1},
)
_VERIFY_INPUT_VALIDATOR = _verdicts_validator(
    decision=validation.NON_EMPTY_STR,
    severity=validation.NON_EMPTY_STR,
    anchor_line={"type": ["integer", "string"]},
    min_properties=1,
)


@dataclass(frozen=True)
class VerifierVerdict:
    """Verifier decision and reason for a single finding (`F01`, ...)."""

    decision: VerifierDecision
    reason: str
    severity: Severity | None = None
    anchor_line: int | None = None


def _fenced_field(label: str, text: str) -> list[str]:
    if not text:
        return [f"- **{label}:** none"]
    fence = plan.markdown_fence(text)
    return [
        f"- **{label}:**",
        f"  {fence}text",
        *(f"  {line}" for line in text.splitlines()),
        f"  {fence}",
    ]


def _format_candidate_finding(finding: Finding, rule: Rule | None) -> list[str]:
    guidance = rule.guidance if rule is not None else "none"
    return [
        f"### [{finding.id}] `{finding.file}:{finding.line}` "
        f"(`{finding.rule_id}`, `{finding.severity.value}`)",
        *(
            [f"- **Rule Title:** {rule.title}"]
            if rule is not None and rule.title
            else []
        ),
        f"- **Rule Citation:** {finding.doc or 'none'}",
        *(
            [f"- **Section Overview:** {rule.section_overview}"]
            if rule is not None and rule.section_overview
            else []
        ),
        *(
            [f"- **Rule Invariant:** {rule.invariant}"]
            if rule is not None and rule.invariant
            else []
        ),
        f"- **Rule Guidance:** {guidance}",
        *_fenced_field("Reported Issue", finding.issue),
        *_fenced_field("Proposed Fix", finding.suggestion),
        "",
    ]


def render_verifier_prompt(
    findings: Sequence[Finding],
    rules_by_id: Mapping[str, Rule],
    files_by_path: Mapping[str, FileDiff] | None = None,
    *,
    repo_root: Path,
    commit_message: str = "",
    base_ref: str = plan.DEFAULT_BASE_REF,
    patch_path: Path = Path("verifier.patch"),
) -> plan.RenderedPrompt:
    """Renders `verifier.prompt.md` for candidate `FIX_NOW` findings."""
    base_header: list[str] = [
        "# Second-Stage Finding Verification (finding-verifier)",
        "",
        f"- **Checkout Path:** `{repo_root}`",
        f"- **Base Ref:** `{base_ref}`",
    ]
    body_prefix: list[str] = [
        f"> {plan.DATA_BOUNDARY_NOTICE}",
        "",
        *plan.render_change_description(commit_message),
        "## Candidate Findings to Verify",
        "",
    ]
    for finding in findings:
        body_prefix.extend(
            _format_candidate_finding(finding, rules_by_id.get(finding.rule_id))
        )

    out_dir = patch_path.parent
    ids = [f.id for f in findings] or ["F01"]
    yaml_entries: list[str] = []
    for fid in ids:
        yaml_entries.extend(
            [
                f"  {fid}:",
                "    decision: CONFIRMED | REFUTED | DUPLICATE | "
                "HUMAN_DECISION",
                '    reason: "<one sentence citing file:line '
                '(prefix with REFUTATION_CODE: when REFUTED)>"',
            ]
        )
    tail: list[str] = [
        "## Output Format",
        "",
        "Record a verdict for every candidate finding (`F01`, `F02`, ...) "
        "by piping YAML on stdin (optional keys per verdict: `severity`, "
        "`anchor_line`):",
        "",
        "```bash",
        f"{plan.reviewer_invocation()} verify "
        f"--out-dir {shlex.quote(str(out_dir))} --input - <<'EOF'",
        "verdicts:",
        *yaml_entries,
        "EOF",
        "```",
        "",
    ]

    candidate_files: list[FileDiff] = []
    if files_by_path:
        for path in dict.fromkeys(f.file for f in findings):
            if path in files_by_path:
                candidate_files.append(files_by_path[path])
            elif path != "COMMIT_EDITMSG":
                raise ValueError(
                    f"Candidate finding file not in diff: {path!r}"
                )
    return plan.render_diff_section(
        base_header=base_header,
        body_prefix=body_prefix,
        tail=tail,
        files=candidate_files,
        patch_path=patch_path,
    )


def _parse_verdict_entry(fid: str, entry: Mapping[str, Any]) -> VerifierVerdict:
    dec = validation.parse_enum(
        VerifierDecision,
        entry["decision"].strip().upper(),
        message=f"Invalid decision '{entry['decision']}' for {fid}.",
        code="invalid_decision",
        hint="use CONFIRMED|REFUTED|DUPLICATE|HUMAN_DECISION",
    )
    sev: Severity | None = None
    if entry.get("severity") is not None:
        sev = validation.parse_enum(
            Severity,
            str(entry["severity"]).strip().lower().replace("_", "-"),
            message=f"Invalid severity '{entry['severity']}' for {fid}.",
            code="invalid_severity",
            hint="use one of: blocking, should-fix, nit",
        )
    anc = (
        validation.parse_line_number(
            entry["anchor_line"], flag_label="anchor_line"
        )
        if entry.get("anchor_line") is not None
        else None
    )
    return VerifierVerdict(
        decision=dec,
        reason=entry["reason"].strip(),
        severity=sev,
        anchor_line=anc,
    )


def parse_verify_input(text: str) -> dict[str, VerifierVerdict]:
    """Parses and validates a `verify --input` YAML/JSON payload."""
    raw = validation.load_yaml_text(text, _VERIFY_INPUT_VALIDATOR)
    return validation.parse_unique_keyed_map(
        raw["verdicts"],
        normalize_key=lambda raw_fid: raw_fid.strip().upper(),
        parse_value=_parse_verdict_entry,
        duplicate_code="duplicate_verdict",
        duplicate_hint="include each candidate ID at most once",
    )


def validate_and_build_verdicts(
    verdicts: Mapping[str, VerifierVerdict],
    *,
    candidate_files: Mapping[str, str],
    files_by_path: Mapping[str, FileDiff] | None = None,
) -> dict[str, VerifierVerdict]:
    """Validates completeness against `candidate_files` and `anchor_line`."""
    missing_ids = [fid for fid in candidate_files if fid not in verdicts]
    if missing_ids:
        raise ReviewerError(
            "Missing verdicts for candidate finding(s): "
            f"{', '.join(missing_ids)}.",
            code="missing_verdicts",
            hint="include every candidate finding ID under `verdicts:`",
        )
    unknown_ids = [fid for fid in verdicts if fid not in candidate_files]
    if unknown_ids:
        raise ReviewerError(
            f"Unknown candidate finding ID(s): {', '.join(unknown_ids)}.",
            code="unknown_verdict_id",
            hint=(
                "use only candidate IDs from verifier.prompt.md: "
                f"{', '.join(candidate_files)}"
            ),
        )
    if not files_by_path:
        return dict(verdicts)
    for fid, verdict in verdicts.items():
        if verdict.anchor_line is None:
            continue
        file_path = candidate_files[fid]
        if file_path == "COMMIT_EDITMSG":
            continue
        if file_path not in files_by_path:
            raise ValueError(
                f"Candidate finding file not in diff: {file_path!r}"
            )
        pw_findings.require_line_in_diff(
            files_by_path[file_path],
            file_path,
            verdict.anchor_line,
            label=(
                f"Anchor line {verdict.anchor_line} for {fid} "
                f"in '{file_path}'"
            ),
        )
    return dict(verdicts)


def parse_verifier_from_text(text: str) -> dict[str, VerifierVerdict]:
    """Parses and validates a `verifier.response.json` string."""
    raw = validation.load_json_text(text, _VERIFIER_VALIDATOR)
    return {
        finding_id: VerifierVerdict(
            decision=VerifierDecision(entry["decision"]),
            reason=entry["reason"].strip(),
            severity=(
                Severity(entry["severity"]) if "severity" in entry else None
            ),
            anchor_line=entry.get("anchor_line"),
        )
        for finding_id, entry in raw["verdicts"].items()
    }


def _serialize_verdict(verdict: VerifierVerdict) -> dict[str, Any]:
    out: dict[str, Any] = {
        "decision": verdict.decision.value,
        "reason": verdict.reason,
    }
    if verdict.severity is not None:
        out["severity"] = verdict.severity.value
    if verdict.anchor_line is not None:
        out["anchor_line"] = verdict.anchor_line
    return out


def serialize_verifier_text(
    verdicts: Mapping[str, VerifierVerdict],
) -> str:
    """Serializes and validates `verdicts` as `verifier.response.json` text."""
    verdicts_dict = {fid: _serialize_verdict(v) for fid, v in verdicts.items()}
    json_text = (
        json.dumps({"verdicts": verdicts_dict}, indent=2, allow_nan=False)
        + "\n"
    )
    parse_verifier_from_text(json_text)
    return json_text


def _apply_verdict(finding: Finding, verdict: VerifierVerdict) -> Finding:
    line = (
        verdict.anchor_line if verdict.anchor_line is not None else finding.line
    )
    match verdict.decision:
        case VerifierDecision.REFUTED:
            return replace(
                finding,
                disposition=Disposition.REFUTED,
                reason=verdict.reason,
            )
        case VerifierDecision.DUPLICATE:
            return replace(
                finding,
                disposition=Disposition.DUPLICATE,
                reason=verdict.reason,
            )
        case VerifierDecision.HUMAN_DECISION:
            # HUMAN_DECISION findings are advisory: allow downgrading severity
            # and cap `blocking` at `should-fix`, but never escalate.
            severity = finding.severity
            if (
                verdict.severity is not None
                and verdict.severity.rank < severity.rank
            ):
                severity = verdict.severity
            if severity == Severity.BLOCKING:
                severity = Severity.SHOULD_FIX
            return replace(
                finding,
                line=line,
                severity=severity,
                disposition=Disposition.HUMAN_DECISION,
                reason=verdict.reason,
            )
        case VerifierDecision.CONFIRMED:
            severity = (
                verdict.severity
                if verdict.severity is not None
                else finding.severity
            )
            disposition = (
                Disposition.NIT
                if severity == Severity.NIT
                else Disposition.FIX_NOW
            )
            return replace(
                finding,
                line=line,
                severity=severity,
                disposition=disposition,
                reason=verdict.reason,
            )
        case _:
            raise AssertionError(
                f"Unhandled VerifierDecision: {verdict.decision!r}"
            )


def apply_verifier_verdicts(
    findings: Sequence[Finding],
    verdicts: Mapping[str, VerifierVerdict],
) -> list[Finding]:
    """Updates `findings` with matching `VerifierVerdict`s by ID."""
    fix_now_ids = {
        f.id for f in findings if f.disposition == Disposition.FIX_NOW
    }
    if missing := sorted(fix_now_ids - set(verdicts)):
        raise ValueError(
            "Missing verifier verdict(s) for FIX_NOW finding(s): "
            f"{', '.join(missing)}"
        )
    if unknown := sorted(set(verdicts) - fix_now_ids):
        raise ValueError(
            "Unknown or non-FIX_NOW verifier verdict ID(s): "
            f"{', '.join(unknown)}"
        )
    return [
        _apply_verdict(f, verdicts[f.id]) if f.id in fix_now_ids else f
        for f in findings
    ]
