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
"""Pure review report assembly and `report.md` Markdown rendering."""

from __future__ import annotations

from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from enum import Enum
from pathlib import Path

from pw_review import plan, risk, suite, verifier
from pw_review.findings import (
    ChecklistItem,
    ChecklistState,
    Disposition,
    Finding,
    RuleEvaluation,
    apply_nit_budget,
    audit_checklist,
    triage_findings,
)
from pw_review.suite import Category

_CATEGORY_PRIORITY: dict[Category, int] = {
    Category.BUG: 0,
    Category.SEC: 1,
    Category.BUILD: 2,
    Category.API: 3,
    Category.SIZE: 4,
    Category.TEST: 5,
    Category.DOCS: 6,
    Category.STYLE: 7,
}


class ReviewVerdict(str, Enum):
    """Overall code review verdict."""

    PASS = "PASS"
    NEEDS_FIXES = "NEEDS_FIXES"
    INCOMPLETE_CHECKLIST = "INCOMPLETE_CHECKLIST"
    PENDING_VERIFICATION = "PENDING_VERIFICATION"


@dataclass(frozen=True)
class ReviewReport:
    """Final review result written to `report.json` and `report.md`."""

    verdict: ReviewVerdict
    checklist_items: tuple[ChecklistItem, ...] = ()
    findings: tuple[Finding, ...] = ()
    pending_verifier_prompt: Path | None = None
    risk_assessment: risk.RiskAssessment | None = None


@dataclass(frozen=True)
class PartitionedFindings:
    """Findings grouped by report disposition bucket."""

    fix_now: tuple[Finding, ...]
    human_decision: tuple[Finding, ...]
    nits: tuple[Finding, ...]
    suppressed: tuple[Finding, ...]


def _fix_now_sort_key(finding: Finding) -> tuple[int, int, str]:
    return (
        _CATEGORY_PRIORITY[finding.category],
        -finding.severity.rank,
        finding.id,
    )


def partition_findings(items: Sequence[Finding]) -> PartitionedFindings:
    """Groups `items` by disposition, sorting `fix_now` by category priority."""
    fix_now: list[Finding] = []
    human_decision: list[Finding] = []
    nits: list[Finding] = []
    suppressed: list[Finding] = []
    for finding in items:
        if finding.disposition == Disposition.FIX_NOW:
            fix_now.append(finding)
        elif finding.disposition == Disposition.HUMAN_DECISION:
            human_decision.append(finding)
        elif finding.disposition == Disposition.NIT:
            nits.append(finding)
        else:
            suppressed.append(finding)
    fix_now.sort(key=_fix_now_sort_key)
    return PartitionedFindings(
        fix_now=tuple(fix_now),
        human_decision=tuple(human_decision),
        nits=tuple(nits),
        suppressed=tuple(suppressed),
    )


def _compute_verdict(
    checklist_items: Sequence[ChecklistItem],
    findings: Sequence[Finding],
) -> ReviewVerdict:
    if any(item.state != ChecklistState.COMPLETE for item in checklist_items):
        return ReviewVerdict.INCOMPLETE_CHECKLIST
    if any(f.disposition == Disposition.FIX_NOW for f in findings):
        return ReviewVerdict.NEEDS_FIXES
    return ReviewVerdict.PASS


def _format_finding_block(finding: Finding) -> list[str]:
    header = (
        f"### [{finding.id}] `{finding.file}:{finding.line}` — "
        f"`{finding.rule_id}` (`{finding.severity.value}`, "
        f"`{finding.category.value}`)"
    )
    lines = [header, ""]
    if finding.doc:
        lines.append(f"- **Doc:** {finding.doc}")
    if finding.quote:
        lines.append(f"- **Quote:** > {finding.quote}")
    lines.append(f"- **Issue:** {finding.issue}")
    if finding.disposition == Disposition.HUMAN_DECISION and finding.reason:
        lines.append(f"- **Decision Context:** {finding.reason}")
    if finding.suggestion:
        fence = plan.markdown_fence(finding.suggestion)
        lines.extend(
            [
                "- **Suggestion:**",
                f"  {fence}",
                *(f"  {line}" for line in finding.suggestion.splitlines()),
                f"  {fence}",
            ]
        )
    lines.append("")
    return lines


def render_risk_scorecard(assessment: risk.RiskAssessment) -> list[str]:
    """Renders the Markdown Risk Scorecard section for `report.md`."""
    lines = [
        "## Risk Scorecard",
        "",
        f"> {plan.DATA_BOUNDARY_NOTICE}",
        "",
        f"- **Overall Risk:** `{assessment.overall_risk.value.upper()}`",
        f"- **Base Risk:** `{assessment.base_risk.value.upper()}`",
    ]
    if assessment.owners:
        owners_str = ", ".join(f"`{o}`" for o in assessment.owners)
        lines.append(f"- **Owners:** {owners_str}")
    if assessment.reasons:
        lines.append("- **Risk Reasons:**")
        for reason in assessment.reasons:
            lines.append(f"  - {reason}")
    lines.append("")
    if assessment.rule_risks:
        lines.extend(
            [
                "| Rule ID | Risk Class | Grade | Evidence |",
                "| :--- | :--- | :--- | :--- |",
            ]
        )
        for rule_risk in assessment.rule_risks:
            lines.append(
                f"| `{plan.escape_markdown_table_cell(rule_risk.rule_id)}` | "
                f"`{rule_risk.risk_class.value.upper()}` | "
                f"`{rule_risk.level.value.upper()}` | "
                f"{plan.escape_markdown_table_cell(rule_risk.evidence)} |"
            )
        lines.append("")
    return lines


def render_report_markdown(
    review_report: ReviewReport, *, show_all: bool = False
) -> str:
    """Renders `report.md` grouped by disposition and filtered findings."""
    buckets = partition_findings(review_report.findings)
    complete_count = sum(
        1
        for item in review_report.checklist_items
        if item.state == ChecklistState.COMPLETE
    )

    lines: list[str] = [
        "# Code Review Report",
        "",
        f"- **Verdict:** `{review_report.verdict.value}`",
        *(
            [
                "- **Overall Risk:** "
                f"`{review_report.risk_assessment.overall_risk.value.upper()}`"
            ]
            if review_report.risk_assessment is not None
            else []
        ),
        f"- **Actionable Findings (`FIX_NOW`):** {len(buckets.fix_now)}",
        "- **Needs Human Decision (`HUMAN_DECISION`):** "
        f"{len(buckets.human_decision)}",
        f"- **Nits (`NIT`):** {len(buckets.nits)}",
        f"- **Suppressed / Filtered:** {len(buckets.suppressed)}",
        f"- **Checklist Audit:** {complete_count}/"
        f"{len(review_report.checklist_items)} complete",
        "",
    ]
    if review_report.risk_assessment is not None:
        lines.extend(render_risk_scorecard(review_report.risk_assessment))
    for heading, group in (
        ("## Actionable Findings (`FIX_NOW`)", buckets.fix_now),
        ("## Needs Human Decision (`HUMAN_DECISION`)", buckets.human_decision),
        ("## Nits (`NIT`)", buckets.nits),
    ):
        lines.extend([heading, ""])
        if group:
            for finding in group:
                lines.extend(_format_finding_block(finding))
        else:
            lines.extend(["_None._", ""])

    if show_all and buckets.suppressed:
        lines.extend(
            [
                "## Suppressed & Filtered Findings",
                "",
                "| ID | File:Line | Rule ID | Disposition | Reason |",
                "| :--- | :--- | :--- | :--- | :--- |",
            ]
        )
        for finding in buckets.suppressed:
            lines.append(
                f"| `{plan.escape_markdown_table_cell(finding.id)}` | "
                f"`{plan.escape_markdown_table_cell(finding.file)}:"
                f"{finding.line}` | "
                f"`{plan.escape_markdown_table_cell(finding.rule_id)}` | "
                f"`{finding.disposition.value}` | "
                f"{plan.escape_markdown_table_cell(finding.reason)} |"
            )
        lines.append("")

    audit_items = (
        list(review_report.checklist_items)
        if show_all
        else [
            item
            for item in review_report.checklist_items
            if item.state != ChecklistState.COMPLETE
        ]
    )
    if audit_items:
        lines.extend(
            [
                "## Checklist Audit",
                "",
                "| Prompt ID | Rule ID | State | Status | Evidence |",
                "| :--- | :--- | :--- | :--- | :--- |",
            ]
        )
        for item in audit_items:
            status_str = item.status.value if item.status is not None else "-"
            lines.append(
                f"| `{plan.escape_markdown_table_cell(item.prompt_id)}` | "
                f"`{plan.escape_markdown_table_cell(item.rule_id)}` | "
                f"`{item.state.value}` | `{status_str}` | "
                f"{plan.escape_markdown_table_cell(item.evidence)} |"
            )
        lines.append("")

    if not show_all and (complete_count or buckets.suppressed):
        hidden_parts: list[str] = []
        if complete_count:
            hidden_parts.append(f"{complete_count} complete checklist item(s)")
        if buckets.suppressed:
            hidden_parts.append(
                f"{len(buckets.suppressed)} suppressed finding(s)"
            )
        lines.extend(
            [
                f"_... {', '.join(hidden_parts)} hidden; "
                "re-run with --all to inspect._",
                "",
            ]
        )

    return "\n".join(lines)


def _risk_rules_for_prompt(
    prompt: plan.ReviewPrompt,
    rules_by_id: Mapping[str, suite.Rule],
    prompt_responses: Mapping[str, RuleEvaluation],
) -> list[suite.Rule]:
    # Include pruned risk rules only when the reviewer explicitly reported them:
    # omitting them would ignore FAILs on pruned rules, while adding all
    # pruned_rule_ids would fail-closed omitted rules to HIGH as missing.
    extra_ids = (rid for rid in prompt_responses if rid in rules_by_id)
    all_ids = dict.fromkeys((*prompt.rule_ids, *extra_ids))
    return [rules_by_id[rid] for rid in all_ids]


def create_review_report(
    review_plan: plan.ReviewPlan,
    responses_by_prompt: Mapping[str, Mapping[str, RuleEvaluation]],
    *,
    verifier_verdicts: Mapping[str, verifier.VerifierVerdict] | None = None,
) -> ReviewReport:
    """Builds a `ReviewReport` from `review_plan`, responses, and verdicts."""
    rules_by_prompt = {
        prompt.prompt_id: [
            review_plan.rules_by_id[rid] for rid in prompt.rule_ids
        ]
        for prompt in review_plan.prompts
    }
    checklist_items = audit_checklist(rules_by_prompt, responses_by_prompt)
    triaged = triage_findings(review_plan.rules_by_id, responses_by_prompt)
    if verifier_verdicts is not None:
        triaged = verifier.apply_verifier_verdicts(triaged, verifier_verdicts)
    budgeted = apply_nit_budget(triaged)
    verdict = _compute_verdict(checklist_items, budgeted)
    risk_rules_by_prompt = {
        prompt.prompt_id: _risk_rules_for_prompt(
            prompt,
            review_plan.rules_by_id,
            responses_by_prompt.get(prompt.prompt_id, {}),
        )
        for prompt in review_plan.prompts
    }
    risk_assessment = risk.evaluate_risk(
        review_plan.risk_policies,
        review_plan.files_by_path,
        risk_rules_by_prompt,
        responses_by_prompt,
        budgeted,
    )
    return ReviewReport(
        verdict=verdict,
        checklist_items=tuple(checklist_items),
        findings=tuple(budgeted),
        risk_assessment=risk_assessment,
    )
