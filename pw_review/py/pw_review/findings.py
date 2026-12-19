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
"""Pure review response validation, checklist auditing, and finding triage."""

from __future__ import annotations

from collections.abc import Mapping, Sequence
from dataclasses import dataclass, replace
from enum import Enum
import json
import re
from typing import Any

from jsonschema import Draft202012Validator  # type: ignore[import-untyped]

from pw_review import diff, validation
from pw_review.errors import ReviewerError
from pw_review.suite import (
    Category,
    RiskLevel,
    Rule,
    Severity,
)

_MAX_NITS = 3


class FindingScope(str, Enum):
    """Whether a finding applies to lines inside or outside the diff."""

    IN_DIFF = "in-diff"
    OUT_OF_DIFF = "out-of-diff"


class RuleStatus(str, Enum):
    """Evaluation result for a single review rule."""

    PASS = "PASS"
    CONCERNS = "CONCERNS"
    FAIL = "FAIL"


class ChecklistState(str, Enum):
    """Completeness state for an assigned rule in `manifest.json`."""

    COMPLETE = "COMPLETE"
    MISSING_RESPONSE = "MISSING_RESPONSE"
    MISSING_RULE = "MISSING_RULE"


class Disposition(str, Enum):
    """Action or filter category assigned to a review finding."""

    FIX_NOW = "FIX_NOW"
    NIT = "NIT"
    SUPPRESSED_NIT_BUDGET = "SUPPRESSED_NIT_BUDGET"
    OUT_OF_DIFF = "OUT_OF_DIFF"
    DUPLICATE = "DUPLICATE"
    REFUTED = "REFUTED"
    HUMAN_DECISION = "HUMAN_DECISION"


_RESPOND_INPUT_SCHEMA: dict[str, Any] = {
    "type": "object",
    "minProperties": 1,
    "additionalProperties": False,
    "properties": {
        "risk": validation.string_map_schema(
            {
                "type": "object",
                "required": ["level"],
                "additionalProperties": False,
                "properties": {
                    "level": validation.NON_EMPTY_STR,
                    "evidence": {"type": "string"},
                },
            }
        ),
        "findings": {
            "type": "array",
            "items": {
                "type": "object",
                "required": ["rule", "file", "line", "severity", "issue"],
                "additionalProperties": False,
                "properties": {
                    "rule": validation.NON_EMPTY_STR,
                    "file": validation.NON_EMPTY_STR,
                    "line": {"type": ["integer", "string"]},
                    "severity": validation.NON_EMPTY_STR,
                    "issue": validation.NON_EMPTY_STR,
                    "suggestion": {"type": "string"},
                    "scope": validation.NON_EMPTY_STR,
                },
            },
        },
    },
}
_RESPOND_INPUT_VALIDATOR: Draft202012Validator = (  # type: ignore[valid-type]
    Draft202012Validator(_RESPOND_INPUT_SCHEMA)
)

_RESPONSE_JSON_SCHEMA: dict[str, Any] = {
    "$schema": "https://json-schema.org/draft/2020-12/schema",
    "title": "PigweedReviewPromptResponse",
    "type": "object",
    "required": ["rules"],
    "additionalProperties": False,
    "properties": {
        "rules": {
            "type": "object",
            "additionalProperties": {
                "type": "object",
                "required": ["status", "evidence"],
                "additionalProperties": False,
                "properties": {
                    "status": {
                        "type": "string",
                        "enum": [s.value for s in RuleStatus],
                    },
                    "risk_level": {
                        "type": "string",
                        "enum": [lvl.value for lvl in RiskLevel],
                    },
                    "evidence": validation.NON_EMPTY_STR,
                    "findings": {
                        "type": "array",
                        "items": {
                            "type": "object",
                            "required": ["file", "line", "severity", "issue"],
                            "additionalProperties": False,
                            "properties": {
                                "file": validation.NON_EMPTY_STR,
                                "line": {"type": "integer", "minimum": 1},
                                "severity": {
                                    "type": "string",
                                    "enum": [s.value for s in Severity],
                                },
                                "issue": validation.NON_EMPTY_STR,
                                "suggestion": {"type": "string"},
                                "scope": {
                                    "type": "string",
                                    "enum": [s.value for s in FindingScope],
                                },
                            },
                        },
                    },
                },
            },
        },
    },
}

_RESPONSE_VALIDATOR: Draft202012Validator = (  # type: ignore[valid-type]
    Draft202012Validator(_RESPONSE_JSON_SCHEMA)
)


@dataclass(frozen=True)
class RawFinding:
    """A single finding entry parsed from `<prompt_id>.response.json`."""

    file: str
    line: int
    severity: Severity = Severity.SHOULD_FIX
    issue: str = ""
    suggestion: str = ""
    scope: FindingScope = FindingScope.IN_DIFF


@dataclass(frozen=True)
class RuleEvaluation:
    """Evaluation result and findings for one rule."""

    status: RuleStatus
    evidence: str
    findings: tuple[RawFinding, ...] = ()
    risk_level: RiskLevel | None = None


@dataclass(frozen=True)
class ChecklistItem:
    """Audit status for a single assigned Rule in `manifest.json`."""

    prompt_id: str
    rule_id: str
    state: ChecklistState
    status: RuleStatus | None = None
    evidence: str = ""


# Why: flat dataclass holding a review finding and its rule metadata.
# pylint: disable=too-many-instance-attributes
@dataclass(frozen=True)
class Finding:
    """A review finding with rule metadata and a sequential ID (`F01`, ...)."""

    id: str
    rule_id: str
    file: str
    line: int
    severity: Severity = Severity.SHOULD_FIX
    category: Category = Category.STYLE
    doc: str = ""
    quote: str = ""
    issue: str = ""
    suggestion: str = ""
    disposition: Disposition = Disposition.FIX_NOW
    reason: str = ""
    scope: FindingScope = FindingScope.IN_DIFF


@dataclass(frozen=True)
class RiskEntry:
    """Validated risk evaluation entry for a single rule."""

    rule_id: str
    level: RiskLevel
    evidence: str


def require_line_in_diff(
    file_diff: diff.FileDiff,
    file_path: str,
    line_num: int,
    *,
    label: str,
    hint_suffix: str = "",
) -> None:
    """Validates that `line_num` lies inside a hunk of `file_diff`."""
    if file_diff.contains_line(line_num):
        return
    ranges = file_diff.hunk_line_ranges
    ranges_str = (
        ", ".join(f"{start}-{end}" for start, end in ranges)
        if ranges
        else "none (deletion-only or pure-rename diff)"
    )
    raise ReviewerError(
        f"{label} is outside diff hunks.",
        code="line_not_in_diff",
        hint=(
            f"valid new-file hunk line ranges for {file_path}: "
            f"{ranges_str}{hint_suffix}"
        ),
    )


def resolve_rule_id(
    raw_rule: str,
    rule_ids: Sequence[str],
    pruned_rule_ids: Sequence[str],
    *,
    prompt_id: str,
) -> str:
    """Resolves a short or qualified rule ID against a prompt's rules."""
    cleaned = raw_rule.strip()
    allowed = tuple(dict.fromkeys((*rule_ids, *pruned_rule_ids)))
    if cleaned in allowed:
        return cleaned
    short_matches = [rid for rid in allowed if rid.split("/", 1)[-1] == cleaned]
    if len(short_matches) == 1:
        return short_matches[0]
    if len(short_matches) > 1:
        ambiguous = ", ".join(short_matches)
        raise ReviewerError(
            f"Ambiguous rule '{cleaned}' for prompt '{prompt_id}'.",
            code="ambiguous_rule",
            hint=f"use a qualified rule ID: {ambiguous}",
        )
    valid = ", ".join(allowed)
    raise ReviewerError(
        f"Unknown rule '{cleaned}' for prompt '{prompt_id}'.",
        code="unknown_rule",
        hint=f"use one of: {valid}",
    )


def _parse_risk_entry(
    rule_id: str,
    raw_level: str,
    raw_evidence: str,
) -> RiskEntry:
    norm_level = raw_level.strip().lower().replace("n/a", "na")
    level = validation.parse_enum(
        RiskLevel,
        norm_level,
        message=f"Invalid risk level '{raw_level}' for rule '{rule_id}'.",
        code="invalid_risk_level",
        hint="use one of: na, low, medium, high",
    )
    return RiskEntry(
        rule_id=rule_id,
        level=level,
        evidence=raw_evidence.strip() or "Evaluated in diff.",
    )


def _parse_finding_dict(
    entry: Mapping[str, Any],
    *,
    prompt_id: str,
    rule_ids: Sequence[str],
    pruned_rule_ids: Sequence[str],
    files_by_path: Mapping[str, diff.FileDiff],
) -> tuple[str, RawFinding]:
    rule_id = resolve_rule_id(
        entry["rule"],
        rule_ids,
        pruned_rule_ids,
        prompt_id=prompt_id,
    )
    # Strip diff path prefixes ("a/", "b/", "./") so paths match diff keys.
    file_str = re.sub(r"^(?:[ab]|\.)/", "", entry["file"].strip())
    if not diff.is_safe_repo_path(file_str):
        raise ReviewerError(
            f"Unsafe or empty finding file path '{entry['file']}'.",
            code="invalid_finding_file",
            hint="pass a repo-relative path without '..' or leading '/'",
        )
    line_num = validation.parse_line_number(entry["line"], flag_label="line")
    sev_str = entry["severity"].strip().lower().replace("_", "-")
    severity = validation.parse_enum(
        Severity,
        sev_str,
        message=f"Invalid severity '{entry['severity']}'.",
        code="invalid_severity",
        hint="use one of: blocking, should-fix, nit",
    )
    raw_scope = entry.get("scope", FindingScope.IN_DIFF.value).strip()
    scope = validation.parse_enum(
        FindingScope,
        raw_scope,
        message=f"Invalid scope '{raw_scope}'.",
        code="invalid_scope",
        hint="use one of: in-diff, out-of-diff",
    )

    if files_by_path and file_str != "COMMIT_EDITMSG":
        if file_str not in files_by_path:
            valid_paths = ", ".join(sorted(files_by_path))
            raise ReviewerError(
                f"Finding file '{file_str}' is not in the reviewed diff.",
                code="invalid_finding_file",
                hint=f"use a changed file ({valid_paths}) or COMMIT_EDITMSG",
            )
        if scope == FindingScope.IN_DIFF:
            require_line_in_diff(
                files_by_path[file_str],
                file_str,
                line_num,
                label=f"Line {line_num} of '{file_str}'",
                hint_suffix=" (or set scope: out-of-diff)",
            )

    return rule_id, RawFinding(
        file=file_str,
        line=line_num,
        severity=severity,
        issue=entry["issue"].strip(),
        suggestion=entry.get("suggestion", "").strip(),
        scope=scope,
    )


def parse_respond_input(
    text: str,
    *,
    prompt_id: str,
    rule_ids: Sequence[str],
    pruned_rule_ids: Sequence[str],
    files_by_path: Mapping[str, diff.FileDiff],
) -> tuple[dict[str, RiskEntry], dict[str, list[RawFinding]]]:
    """Parses and validates a `respond --input` YAML/JSON payload."""
    raw = validation.load_yaml_text(text, _RESPOND_INPUT_VALIDATOR)
    risk_by_rule = validation.parse_unique_keyed_map(
        raw.get("risk") or {},
        normalize_key=lambda raw_rule: resolve_rule_id(
            raw_rule, rule_ids, pruned_rule_ids, prompt_id=prompt_id
        ),
        parse_value=lambda rule_id, raw_val: _parse_risk_entry(
            rule_id, raw_val["level"], raw_val.get("evidence", "")
        ),
        duplicate_code="duplicate_risk",
        duplicate_hint="include each risk rule ID at most once",
    )
    findings_by_rule: dict[str, list[RawFinding]] = {}
    for item in raw.get("findings") or ():
        rid, raw_finding = _parse_finding_dict(
            item,
            prompt_id=prompt_id,
            rule_ids=rule_ids,
            pruned_rule_ids=pruned_rule_ids,
            files_by_path=files_by_path,
        )
        findings_by_rule.setdefault(rid, []).append(raw_finding)
    return risk_by_rule, findings_by_rule


def build_rule_evaluations(
    rule_ids: Sequence[str],
    rules_by_id: Mapping[str, Rule],
    risk_by_rule: Mapping[str, RiskEntry],
    findings_by_rule: Mapping[str, Sequence[RawFinding]],
) -> dict[str, RuleEvaluation]:
    """Builds validated per-rule evaluations with implicit `PASS` defaults."""
    ordered_ids = list(
        dict.fromkeys((*rule_ids, *findings_by_rule, *risk_by_rule))
    )
    evaluations: dict[str, RuleEvaluation] = {}
    for rid in ordered_ids:
        rule_obj = rules_by_id.get(rid)
        rule_findings = tuple(findings_by_rule.get(rid, ()))
        risk_entry = risk_by_rule.get(rid)
        if rule_findings:
            has_non_nit = any(f.severity != Severity.NIT for f in rule_findings)
            status = RuleStatus.FAIL if has_non_nit else RuleStatus.CONCERNS
            evidence = (
                risk_entry.evidence if risk_entry else rule_findings[0].issue
            )
        else:
            status = RuleStatus.PASS
            evidence = (
                risk_entry.evidence if risk_entry else "Verified in diff."
            )

        risk_level = risk_entry.level if risk_entry else None
        if rule_obj and rule_obj.is_risk_rule and risk_level is None:
            raise ReviewerError(
                f"Risk rule '{rid}' requires a `risk:` entry via --input -.",
                code="missing_risk_evaluation",
                hint="pass --input - with `risk:` (`level` and `evidence`)",
            )
        if rule_obj and not rule_obj.is_risk_rule and risk_entry is not None:
            raise ReviewerError(
                f"Non-risk rule '{rid}' does not accept a `risk:` entry.",
                code="unexpected_risk_evaluation",
                hint="only risk rules accept `risk:` entries",
            )

        evaluations[rid] = RuleEvaluation(
            status=status,
            evidence=evidence,
            findings=rule_findings,
            risk_level=risk_level,
        )
    return evaluations


def _parse_raw_finding(rule_id: str, item: Mapping[str, Any]) -> RawFinding:
    item_file = item["file"].strip()
    if not diff.is_safe_repo_path(item_file):
        raise ValueError(
            f"Rule '{rule_id}' has unsafe finding file path: '{item_file}'."
        )
    return RawFinding(
        file=item_file,
        line=item["line"],
        severity=Severity(item["severity"]),
        issue=item["issue"].strip(),
        suggestion=item.get("suggestion", "").strip(),
        scope=FindingScope(item.get("scope", FindingScope.IN_DIFF.value)),
    )


def parse_response_from_text(text: str) -> dict[str, RuleEvaluation]:
    """Parses and validates a review response JSON string."""
    raw = validation.load_json_text(text, _RESPONSE_VALIDATOR)

    evaluations: dict[str, RuleEvaluation] = {}
    for rule_id, entry in raw["rules"].items():
        status = RuleStatus(entry["status"])
        parsed_findings = tuple(
            _parse_raw_finding(rule_id, item)
            for item in entry.get("findings") or ()
        )
        if status == RuleStatus.PASS and parsed_findings:
            raise ValueError(
                f"Rule '{rule_id}' has status PASS but includes findings."
            )
        if (
            status in (RuleStatus.FAIL, RuleStatus.CONCERNS)
            and not parsed_findings
        ):
            raise ValueError(
                f"Rule '{rule_id}' has status {status.value} but no findings."
            )
        evaluations[rule_id] = RuleEvaluation(
            status=status,
            evidence=entry["evidence"].strip(),
            findings=parsed_findings,
            risk_level=(
                RiskLevel(entry["risk_level"])
                if "risk_level" in entry
                else None
            ),
        )
    return evaluations


def _serialize_raw_finding(finding: RawFinding) -> dict[str, Any]:
    out: dict[str, Any] = {
        "file": finding.file,
        "line": finding.line,
        "severity": finding.severity.value,
        "issue": finding.issue,
    }
    if finding.suggestion:
        out["suggestion"] = finding.suggestion
    if finding.scope != FindingScope.IN_DIFF:
        out["scope"] = finding.scope.value
    return out


def _serialize_evaluation(evaluation: RuleEvaluation) -> dict[str, Any]:
    out: dict[str, Any] = {
        "status": evaluation.status.value,
        "evidence": evaluation.evidence,
    }
    if evaluation.risk_level is not None:
        out["risk_level"] = evaluation.risk_level.value
    if evaluation.findings:
        out["findings"] = [
            _serialize_raw_finding(f) for f in evaluation.findings
        ]
    return out


def serialize_response_text(
    evaluations: Mapping[str, RuleEvaluation],
) -> str:
    """Serializes and validates `evaluations` as response JSON text."""
    rules_dict = {
        rid: _serialize_evaluation(ev) for rid, ev in evaluations.items()
    }
    json_text = (
        json.dumps({"rules": rules_dict}, indent=2, allow_nan=False) + "\n"
    )
    parse_response_from_text(json_text)
    return json_text


def _audit_rule(
    prompt_id: str,
    rule_id: str,
    prompt_evals: Mapping[str, RuleEvaluation] | None,
) -> ChecklistItem:
    if prompt_evals is None:
        return ChecklistItem(
            prompt_id, rule_id, ChecklistState.MISSING_RESPONSE
        )
    evaluation = prompt_evals.get(rule_id)
    if evaluation is None:
        return ChecklistItem(prompt_id, rule_id, ChecklistState.MISSING_RULE)
    return ChecklistItem(
        prompt_id,
        rule_id,
        ChecklistState.COMPLETE,
        status=evaluation.status,
        evidence=evaluation.evidence,
    )


def audit_checklist(
    rules_by_prompt: Mapping[str, Sequence[Rule]],
    responses_by_prompt: Mapping[str, Mapping[str, RuleEvaluation]],
) -> list[ChecklistItem]:
    """Checks that every assigned rule in `rules_by_prompt` has a response."""
    items: list[ChecklistItem] = []
    for prompt_id, rules in rules_by_prompt.items():
        prompt_evals = responses_by_prompt.get(prompt_id)
        for rule in rules:
            items.append(_audit_rule(prompt_id, rule.rule_id, prompt_evals))
    return items


def _triage_single_finding(
    rules_by_id: Mapping[str, Rule],
    finding_id: str,
    rule_id: str,
    raw_finding: RawFinding,
) -> Finding:
    rule = rules_by_id.get(rule_id)
    if rule is None:
        raise ValueError(f"Unknown rule_id in findings: {rule_id!r}")
    doc = rule.doc
    quote = rule.quote
    category = rule.category

    severity = raw_finding.severity
    reason = ""
    if (
        not doc
        and category in (Category.STYLE, Category.DOCS)
        and severity in (Severity.BLOCKING, Severity.SHOULD_FIX)
    ):
        severity = Severity.NIT
        reason = "Downgraded to nit: style rule without doc citation."

    if raw_finding.scope == FindingScope.OUT_OF_DIFF:
        disposition = Disposition.OUT_OF_DIFF
        reason = "Out-of-diff observation."
    elif severity == Severity.NIT:
        disposition = Disposition.NIT
    else:
        disposition = Disposition.FIX_NOW

    return Finding(
        id=finding_id,
        rule_id=rule_id,
        file=raw_finding.file,
        line=raw_finding.line,
        severity=severity,
        category=category,
        doc=doc,
        quote=quote,
        issue=raw_finding.issue,
        suggestion=raw_finding.suggestion,
        disposition=disposition,
        reason=reason,
        scope=raw_finding.scope,
    )


def _dedupe_key(finding: Finding) -> tuple[str, int, str]:
    return (finding.file, finding.line, finding.category.value)


def _dedupe_rank(finding: Finding) -> tuple[bool, int]:
    return (finding.scope == FindingScope.IN_DIFF, finding.severity.rank)


def triage_findings(
    rules_by_id: Mapping[str, Rule],
    responses_by_prompt: Mapping[str, Mapping[str, RuleEvaluation]],
) -> list[Finding]:
    """Converts raw findings into numbered `Finding`s and marks duplicates."""
    candidates: list[Finding] = []
    for prompt_id in sorted(responses_by_prompt):
        prompt_evals = responses_by_prompt[prompt_id]
        for rule_id in sorted(prompt_evals):
            for raw_finding in prompt_evals[rule_id].findings:
                candidates.append(
                    _triage_single_finding(
                        rules_by_id,
                        f"F{len(candidates) + 1:02d}",
                        rule_id,
                        raw_finding,
                    )
                )

    best_by_key: dict[tuple[str, int, str], Finding] = {}
    for finding in candidates:
        key = _dedupe_key(finding)
        prev = best_by_key.get(key)
        if prev is None or _dedupe_rank(finding) > _dedupe_rank(prev):
            best_by_key[key] = finding

    result: list[Finding] = []
    for finding in candidates:
        winner = best_by_key[_dedupe_key(finding)]
        if winner.id != finding.id:
            result.append(
                replace(
                    finding,
                    disposition=Disposition.DUPLICATE,
                    reason=(
                        f"Duplicate of {winner.id} at "
                        f"{finding.file}:{finding.line}."
                    ),
                )
            )
        else:
            result.append(finding)

    return result


def apply_nit_budget(findings: Sequence[Finding]) -> list[Finding]:
    """Keeps at most 3 NIT findings, marking excess as SUPPRESSED_NIT_BUDGET."""
    nit_count = 0
    result: list[Finding] = []
    for finding in findings:
        if finding.disposition != Disposition.NIT:
            result.append(finding)
            continue
        nit_count += 1
        if nit_count <= _MAX_NITS:
            result.append(finding)
            continue
        result.append(
            replace(
                finding,
                disposition=Disposition.SUPPRESSED_NIT_BUDGET,
                reason=f"Suppressed by nit budget (max_nits={_MAX_NITS}).",
            )
        )
    return result
