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
"""Evaluates path-based base risk and per-rule risk rubrics."""

from __future__ import annotations

from collections.abc import Iterable, Mapping, Sequence
from dataclasses import dataclass

from pw_review.diff import FileDiff
from pw_review.findings import (
    Disposition,
    Finding,
    RuleEvaluation,
    RuleStatus,
)
from pw_review.suite import (
    GlobMatcher,
    RiskClass,
    RiskLevel,
    RiskPolicy,
    Rule,
)

_SELF_PROTECTED_GLOBS: tuple[str, ...] = (
    "RISK.yaml",
    "**/RISK.yaml",
    "REVIEW.yaml",
    "**/REVIEW.yaml",
    ".agents/skills/review/**",
    ".agents/agents/suite_reviewer.md",
    ".agents/agents/finding_verifier.md",
    "pw_review/suites/**",
    "pw_review/agents/**",
)
_SELF_PROTECTED_MATCHER = GlobMatcher(_SELF_PROTECTED_GLOBS)


@dataclass(frozen=True)
class BaseRisk:
    """Path-based risk level, reasons, and owners from `RISK.yaml`."""

    level: RiskLevel
    reasons: tuple[str, ...] = ()
    owners: tuple[str, ...] = ()


@dataclass(frozen=True)
class RuleRisk:
    """Evaluated risk level for a single triggered `RISK.yaml` rule."""

    rule_id: str
    risk_class: RiskClass
    level: RiskLevel
    evidence: str


@dataclass(frozen=True)
class RiskAssessment:
    """Combined path-based and rule-level risk assessment."""

    overall_risk: RiskLevel
    base_risk: RiskLevel
    reasons: tuple[str, ...]
    class_levels: dict[RiskClass, RiskLevel]
    rule_risks: tuple[RuleRisk, ...]
    owners: tuple[str, ...]


def compute_base_risk(
    risk_policies: Mapping[str, RiskPolicy],
    file_diffs: Iterable[FileDiff],
) -> BaseRisk:
    """Computes the path-based risk level, reasons, and owners."""
    diffs = list(file_diffs)
    if not diffs:
        return BaseRisk(level=RiskLevel.LOW)

    touched_paths: list[str] = []
    for file_diff in diffs:
        touched_paths.extend(file_diff.touched_paths)
    unique_paths = tuple(dict.fromkeys(touched_paths))

    base_level = RiskLevel.LOW
    reasons: list[str] = []
    owners: list[str] = []

    for path in unique_paths:
        if _SELF_PROTECTED_MATCHER.matches(path):
            base_level = max(base_level, RiskLevel.MEDIUM, key=lambda r: r.rank)
            reasons.append(
                f"Governance/review policy modified (`{path}`) "
                "-> at least MEDIUM."
            )

    for suite_id, policy in risk_policies.items():
        scope_matcher = GlobMatcher(policy.scope, policy.exclude)
        hb_matcher = GlobMatcher(policy.hard_block_globs)
        hb_files = [p for p in unique_paths if hb_matcher.matches(p)]
        if not hb_files and not any(
            scope_matcher.matches(p) for p in unique_paths
        ):
            continue

        owners.extend(policy.owners)
        base_level = max(base_level, policy.min_risk, key=lambda r: r.rank)
        if policy.min_risk.rank >= RiskLevel.MEDIUM.rank:
            reasons.append(
                f"Suite `{suite_id}` sets min_risk={policy.min_risk.value}."
            )
        for path in hb_files:
            base_level = RiskLevel.HIGH
            reasons.append(
                f"Hard-block path `{path}` matched in `{suite_id}` -> HIGH."
            )

    return BaseRisk(
        level=base_level,
        reasons=tuple(dict.fromkeys(reasons)),
        owners=tuple(dict.fromkeys(owners)),
    )


def _evaluate_risk_rule(
    rule: Rule,
    eval_entry: RuleEvaluation | None,
    fix_now_rule_ids: set[str],
    reasons: list[str],
) -> RuleRisk:
    # Rubric-only rules without an explicit risk_class default to reliability.
    r_class = rule.risk_class or RiskClass.REL
    if eval_entry is None:
        reasons.append(
            f"Missing evaluation for risk rule `{rule.rule_id}` -> HIGH."
        )
        return RuleRisk(
            rule_id=rule.rule_id,
            risk_class=r_class,
            level=RiskLevel.HIGH,
            evidence="Missing risk evaluation; escalated to HIGH.",
        )

    if rule.rule_id in fix_now_rule_ids:
        level = RiskLevel.HIGH
    elif eval_entry.risk_level is not None:
        level = eval_entry.risk_level
    elif eval_entry.status == RuleStatus.CONCERNS:
        # Advisory fallback for programmatic callers without explicit risk_level
        # (CLI `respond` requires `risk_level`); PASS/FAIL still fail closed.
        level = RiskLevel.MEDIUM
    else:
        reasons.append(
            f"Missing risk_level for risk rule `{rule.rule_id}` -> HIGH."
        )
        level = RiskLevel.HIGH

    if (
        rule.rubric is not None
        and rule.rubric.is_binary
        and level != RiskLevel.NOT_APPLICABLE
    ):
        level = RiskLevel.HIGH

    return RuleRisk(
        rule_id=rule.rule_id,
        risk_class=r_class,
        level=level,
        evidence=eval_entry.evidence,
    )


def evaluate_risk(
    risk_policies: Mapping[str, RiskPolicy],
    files_by_path: Mapping[str, FileDiff],
    rules_by_prompt: Mapping[str, Sequence[Rule]],
    responses_by_prompt: Mapping[str, Mapping[str, RuleEvaluation]],
    findings: Sequence[Finding] = (),
) -> RiskAssessment | None:
    """Combines path-based risk with per-rule risk evaluations."""
    base = compute_base_risk(risk_policies, files_by_path.values())
    risk_rules: list[tuple[str, Rule]] = []
    for prompt_id, rules in rules_by_prompt.items():
        for rule in rules:
            if rule.is_risk_rule:
                risk_rules.append((prompt_id, rule))
    if not risk_rules and not risk_policies and not base.reasons:
        return None

    fix_now_rule_ids = {
        f.rule_id for f in findings if f.disposition == Disposition.FIX_NOW
    }
    reasons = list(base.reasons)
    risks_by_rule_id: dict[str, RuleRisk] = {}
    for prompt_id, rule in risk_rules:
        eval_entry = responses_by_prompt.get(prompt_id, {}).get(rule.rule_id)
        rule_risk = _evaluate_risk_rule(
            rule, eval_entry, fix_now_rule_ids, reasons
        )
        prev_risk = risks_by_rule_id.get(rule_risk.rule_id)
        if prev_risk is None or rule_risk.level.rank > prev_risk.level.rank:
            risks_by_rule_id[rule_risk.rule_id] = rule_risk

    rule_risks = list(risks_by_rule_id.values())
    class_levels: dict[RiskClass, RiskLevel] = {}
    for rule_risk in rule_risks:
        prev = class_levels.get(rule_risk.risk_class, RiskLevel.NOT_APPLICABLE)
        class_levels[rule_risk.risk_class] = max(
            prev, rule_risk.level, key=lambda r: r.rank
        )

    overall = max(
        (base.level, *class_levels.values()),
        key=lambda r: r.rank,
    )

    return RiskAssessment(
        overall_risk=overall,
        base_risk=base.level,
        reasons=tuple(dict.fromkeys(reasons)),
        class_levels=class_levels,
        rule_risks=tuple(rule_risks),
        owners=base.owners,
    )
