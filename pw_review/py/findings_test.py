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
"""Unit tests for `pw_review.findings`."""

from __future__ import annotations

import json
import unittest

from pw_review import diff, errors, findings, suite, validation


class FindingsTest(unittest.TestCase):
    """Tests for response parsing, checklist auditing, and finding triage."""

    def test_parse_and_serialize_response_json_roundtrip(self) -> None:
        """Verifies JSON response parsing and pure serialization roundtrip."""
        response_payload = {
            "rules": {
                "pw-cpp-core/no-dynamic-allocation": {
                    "status": "FAIL",
                    "evidence": "Line 11 constructs std::vector<int>.",
                    "findings": [
                        {
                            "file": "pw_kvs/flash_memory.cc",
                            "line": 11,
                            "severity": "blocking",
                            "issue": "Heap allocation in core module.",
                            "suggestion": "pw::Vector<int, 8> scratch;",
                        },
                        {
                            "file": "pw_kvs/flash_memory.cc",
                            "line": 42,
                            "severity": "should-fix",
                            "issue": "Pre-existing vector outside diff.",
                            "scope": "out-of-diff",
                        },
                    ],
                },
                "pw-cpp-core/error-handling-status-and-assert": {
                    "status": "PASS",
                    "risk_level": "medium",
                    "evidence": "Returns pw::OkStatus().",
                },
            }
        }
        response_text = json.dumps(response_payload)
        evals = findings.parse_response_from_text(response_text)
        self.assertEqual(len(evals), 2)
        alloc_eval = evals["pw-cpp-core/no-dynamic-allocation"]
        self.assertEqual(alloc_eval.status, findings.RuleStatus.FAIL)
        self.assertIsNone(alloc_eval.risk_level)
        self.assertEqual(len(alloc_eval.findings), 2)
        self.assertEqual(
            alloc_eval.findings[0].severity, suite.Severity.BLOCKING
        )
        self.assertEqual(
            alloc_eval.findings[0].scope, findings.FindingScope.IN_DIFF
        )
        self.assertEqual(
            alloc_eval.findings[1].scope, findings.FindingScope.OUT_OF_DIFF
        )
        self.assertEqual(
            evals["pw-cpp-core/error-handling-status-and-assert"].risk_level,
            suite.RiskLevel.MEDIUM,
        )

        serialized = findings.serialize_response_text(evals)
        self.assertEqual(json.loads(serialized), response_payload)
        self.assertEqual(findings.parse_response_from_text(serialized), evals)

    def test_parse_response_rejects_invalid_json_and_status_mismatch(
        self,
    ) -> None:
        """Verifies validation rejects malformed JSON and status mismatches."""
        with self.assertRaisesRegex(ValueError, "Invalid JSON syntax"):
            findings.parse_response_from_text('{"rules": [unclosed')
        with self.assertRaisesRegex(
            ValueError, "has status FAIL but no findings"
        ):
            findings.parse_response_from_text(
                json.dumps(
                    {"rules": {"r1": {"status": "FAIL", "evidence": "bad"}}}
                )
            )
        with self.assertRaisesRegex(
            ValueError, "has status PASS but includes findings"
        ):
            findings.parse_response_from_text(
                json.dumps(
                    {
                        "rules": {
                            "r1": {
                                "status": "PASS",
                                "evidence": "Checked.",
                                "findings": [
                                    {
                                        "file": "pw_kvs/flash.cc",
                                        "line": 10,
                                        "severity": "nit",
                                        "issue": (
                                            "Unexpected finding on PASS rule."
                                        ),
                                    }
                                ],
                            }
                        }
                    }
                )
            )
        with self.assertRaisesRegex(ValueError, "Schema validation failed"):
            findings.parse_response_from_text(
                json.dumps(
                    {
                        "rules": {
                            "r1": {
                                "status": "INVALID",
                                "evidence": "x",
                            }
                        }
                    }
                )
            )
        with self.assertRaisesRegex(ValueError, "Schema validation failed"):
            findings.parse_response_from_text(
                json.dumps(
                    {
                        "rules": {
                            "r1": {
                                "status": "PASS",
                                "evidence": "   ",
                            }
                        }
                    }
                )
            )
        with self.assertRaisesRegex(ValueError, "Schema validation failed"):
            findings.parse_response_from_text(
                json.dumps({"rules": {}, "unexpected": True})
            )
        with self.assertRaisesRegex(ValueError, "unsafe finding file path"):
            findings.parse_response_from_text(
                json.dumps(
                    {
                        "rules": {
                            "r1": {
                                "status": "FAIL",
                                "evidence": "Bad path.",
                                "findings": [
                                    {
                                        "file": "../../etc/passwd",
                                        "line": 1,
                                        "severity": "blocking",
                                        "issue": "Traversal.",
                                    }
                                ],
                            }
                        }
                    }
                )
            )

    def test_audit_checklist_states(self) -> None:
        """Verifies COMPLETE, MISSING_RESPONSE, and MISSING_RULE."""
        r1 = suite.Rule("r1", "test-suite")
        r2 = suite.Rule("r2", "test-suite")
        rules_by_prompt = {"p1": (r1, r2)}
        responses = {
            "p1": {
                "test-suite/r1": findings.RuleEvaluation(
                    status=findings.RuleStatus.PASS,
                    evidence="Checked.",
                ),
            },
        }
        items = findings.audit_checklist(rules_by_prompt, responses)
        self.assertEqual(len(items), 2)
        self.assertEqual(items[0].rule_id, "test-suite/r1")
        self.assertEqual(items[0].state, findings.ChecklistState.COMPLETE)
        self.assertEqual(items[1].rule_id, "test-suite/r2")
        self.assertEqual(items[1].state, findings.ChecklistState.MISSING_RULE)

        missing_resp = findings.audit_checklist(rules_by_prompt, {})
        self.assertEqual(len(missing_resp), 2)
        self.assertEqual(
            missing_resp[0].state, findings.ChecklistState.MISSING_RESPONSE
        )
        self.assertEqual(
            missing_resp[1].state, findings.ChecklistState.MISSING_RESPONSE
        )

    def test_triage_findings_metadata_downgrade_and_dedup(self) -> None:
        """Verifies rule metadata, uncited downgrade, and deduplication."""
        r_alt = suite.Rule(
            "alt-doc-style",
            "test-suite",
            doc="https://pigweed.dev/other/",
            quote="Other doc quote.",
        )
        r_cited = suite.Rule(
            "cited-style",
            "test-suite",
            doc="https://pigweed.dev/style/",
            quote="Do not do X.",
        )
        r_uncited_style = suite.Rule("uncited-style", "test-suite")
        r_uncited_bug = suite.Rule(
            "uncited-bug",
            "test-suite",
            category=suite.Category.BUG,
        )
        rules_by_id = {
            r_alt.rule_id: r_alt,
            r_cited.rule_id: r_cited,
            r_uncited_style.rule_id: r_uncited_style,
            r_uncited_bug.rule_id: r_uncited_bug,
        }

        responses = {
            "test-suite": {
                "test-suite/alt-doc-style": findings.RuleEvaluation(
                    status=findings.RuleStatus.FAIL,
                    evidence="Checked.",
                    findings=(
                        findings.RawFinding(
                            file="pw_kvs/flash_memory.cc",
                            line=11,
                            severity=suite.Severity.SHOULD_FIX,
                            issue="Should-fix duplicate.",
                        ),
                        findings.RawFinding(
                            file="pw_kvs/flash_memory.cc",
                            line=99,
                            severity=suite.Severity.BLOCKING,
                            issue="Pre-existing out-of-diff context.",
                            scope=findings.FindingScope.OUT_OF_DIFF,
                        ),
                    ),
                ),
                "test-suite/cited-style": findings.RuleEvaluation(
                    status=findings.RuleStatus.FAIL,
                    evidence="Checked.",
                    findings=(
                        findings.RawFinding(
                            file="pw_kvs/flash_memory.cc",
                            line=11,
                            severity=suite.Severity.BLOCKING,
                            issue="Blocking winner.",
                        ),
                        findings.RawFinding(
                            file="pw_kvs/flash_memory.cc",
                            line=99,
                            severity=suite.Severity.SHOULD_FIX,
                            issue="In-diff beats out-of-diff on tie.",
                        ),
                        findings.RawFinding(
                            file="pw_kvs/flash_memory.cc",
                            line=105,
                            severity=suite.Severity.SHOULD_FIX,
                            issue="Follow-up cleanup outside this change.",
                            scope=findings.FindingScope.OUT_OF_DIFF,
                        ),
                    ),
                ),
                "test-suite/uncited-style": findings.RuleEvaluation(
                    status=findings.RuleStatus.CONCERNS,
                    evidence="Checked.",
                    findings=(
                        findings.RawFinding(
                            file="pw_kvs/flash_memory.cc",
                            line=20,
                            severity=suite.Severity.SHOULD_FIX,
                            issue="Uncited style issue.",
                        ),
                    ),
                ),
                "test-suite/uncited-bug": findings.RuleEvaluation(
                    status=findings.RuleStatus.FAIL,
                    evidence="Checked.",
                    findings=(
                        findings.RawFinding(
                            file="pw_kvs/flash_memory.cc",
                            line=11,
                            severity=suite.Severity.SHOULD_FIX,
                            issue="Null pointer dereference.",
                        ),
                    ),
                ),
            }
        }

        triaged = findings.triage_findings(rules_by_id, responses)
        self.assertEqual(len(triaged), 7)
        self.assertEqual(triaged[0].id, "F01")
        self.assertEqual(triaged[0].disposition, findings.Disposition.DUPLICATE)
        self.assertEqual(triaged[1].id, "F02")
        self.assertEqual(triaged[1].disposition, findings.Disposition.DUPLICATE)
        self.assertEqual(triaged[2].id, "F03")
        self.assertEqual(triaged[2].disposition, findings.Disposition.FIX_NOW)
        self.assertEqual(triaged[2].doc, "https://pigweed.dev/style/")
        self.assertEqual(triaged[2].quote, "Do not do X.")
        self.assertEqual(triaged[3].id, "F04")
        self.assertEqual(triaged[3].disposition, findings.Disposition.FIX_NOW)
        self.assertEqual(triaged[4].id, "F05")
        self.assertEqual(
            triaged[4].disposition, findings.Disposition.OUT_OF_DIFF
        )
        self.assertEqual(triaged[5].id, "F06")
        self.assertEqual(triaged[5].severity, suite.Severity.SHOULD_FIX)
        self.assertEqual(triaged[5].disposition, findings.Disposition.FIX_NOW)
        self.assertEqual(triaged[6].id, "F07")
        self.assertEqual(triaged[6].severity, suite.Severity.NIT)
        self.assertEqual(triaged[6].disposition, findings.Disposition.NIT)

    def test_triage_findings_rejects_unknown_rule_and_keeps_uncited_sec(
        self,
    ) -> None:
        """Verifies unknown rule IDs fail and uncited non-style stays active."""
        sec_rule = suite.Rule(
            id="check-bounds",
            suite_id="test-suite",
            section_title="Security",
            title="Check buffer bounds",
            guidance="Validate bounds before indexing.",
            category=suite.Category.SEC,
            doc="",
        )
        sec_responses = {
            "test-suite": {
                sec_rule.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.FAIL,
                    evidence="OOB.",
                    findings=(
                        findings.RawFinding(
                            file="pw_kvs/flash_memory.cc",
                            line=11,
                            severity=suite.Severity.BLOCKING,
                            issue="Unchecked buffer index.",
                        ),
                    ),
                )
            }
        }
        triaged = findings.triage_findings(
            {sec_rule.rule_id: sec_rule}, sec_responses
        )
        self.assertEqual(triaged[0].severity, suite.Severity.BLOCKING)
        self.assertEqual(triaged[0].disposition, findings.Disposition.FIX_NOW)

        with self.assertRaisesRegex(ValueError, "Unknown rule_id"):
            findings.triage_findings({}, sec_responses)

    def test_apply_nit_budget_caps_at_three_nits(self) -> None:
        """Verifies `apply_nit_budget` keeps 3 nits and suppresses the 4th."""
        candidates = (
            findings.Finding(
                id="F01",
                rule_id="test-suite/nit-1",
                file="pw_kvs/flash.cc",
                line=10,
                severity=suite.Severity.NIT,
                disposition=findings.Disposition.NIT,
            ),
            findings.Finding(
                id="F02",
                rule_id="test-suite/nit-2",
                file="pw_kvs/flash.cc",
                line=11,
                severity=suite.Severity.NIT,
                disposition=findings.Disposition.NIT,
            ),
            findings.Finding(
                id="F03",
                rule_id="test-suite/nit-3",
                file="pw_kvs/flash.cc",
                line=12,
                severity=suite.Severity.NIT,
                disposition=findings.Disposition.NIT,
            ),
            findings.Finding(
                id="F04",
                rule_id="test-suite/nit-4",
                file="pw_kvs/flash.cc",
                line=13,
                severity=suite.Severity.NIT,
                disposition=findings.Disposition.NIT,
            ),
            findings.Finding(
                id="F05",
                rule_id="test-suite/fix-now",
                file="pw_kvs/flash.cc",
                line=14,
                severity=suite.Severity.SHOULD_FIX,
                disposition=findings.Disposition.FIX_NOW,
            ),
        )
        budgeted = findings.apply_nit_budget(candidates)
        self.assertEqual(budgeted[0].disposition, findings.Disposition.NIT)
        self.assertEqual(budgeted[1].disposition, findings.Disposition.NIT)
        self.assertEqual(budgeted[2].disposition, findings.Disposition.NIT)
        self.assertEqual(
            budgeted[3].disposition,
            findings.Disposition.SUPPRESSED_NIT_BUDGET,
        )
        self.assertEqual(budgeted[4].disposition, findings.Disposition.FIX_NOW)

    def test_resolve_rule_id_rejects_ambiguous_short_id(self) -> None:
        """Verifies colliding short rule IDs require suite qualification."""
        rule_ids = ("suite-a/shared", "suite-b/shared")
        with self.assertRaises(errors.ReviewerError) as ctx:
            findings.resolve_rule_id("shared", rule_ids, (), prompt_id="multi")
        self.assertEqual(ctx.exception.code, "ambiguous_rule")
        self.assertIn("suite-a/shared", ctx.exception.hint)
        self.assertIn("suite-b/shared", ctx.exception.hint)
        self.assertEqual(
            findings.resolve_rule_id(
                "suite-b/shared", rule_ids, (), prompt_id="multi"
            ),
            "suite-b/shared",
        )
        # Duplicate entries for the same qualified ID are not ambiguous.
        self.assertEqual(
            findings.resolve_rule_id(
                "shared",
                ("suite-a/shared",),
                ("suite-a/shared",),
                prompt_id="s",
            ),
            "suite-a/shared",
        )

    def test_input_helpers_and_validation(self) -> None:
        """Verifies respond input parsers, edge cases, and serialization."""
        for raw, expected in (("12", 12), ("+7", 7), ("L4", 4), ("l9", 9)):
            with self.subTest(raw_line=raw):
                self.assertEqual(
                    validation.parse_line_number(raw, flag_label="--line"),
                    expected,
                )
        for bad_line in (True, 0, -3, "abc"):
            with self.subTest(bad_line=bad_line):
                with self.assertRaises(errors.ReviewerError) as ctx:
                    validation.parse_line_number(bad_line, flag_label="--line")
                self.assertEqual(ctx.exception.code, "invalid_line_number")

        with self.assertRaises(errors.ReviewerError) as ctx:
            validation.parse_unique_keyed_map(
                {"a": 1, "A": 2},
                normalize_key=str.lower,
                parse_value=lambda _k, v: v,
                duplicate_code="duplicate_key",
                duplicate_hint="dedupe keys",
            )
        self.assertEqual(ctx.exception.code, "duplicate_key")

        rule_ids = ("s/r1",)
        pruned_ids = ("s/pruned",)
        self.assertEqual(
            findings.resolve_rule_id(
                "s/r1", rule_ids, pruned_ids, prompt_id="s"
            ),
            "s/r1",
        )
        self.assertEqual(
            findings.resolve_rule_id(
                "pruned", rule_ids, pruned_ids, prompt_id="s"
            ),
            "s/pruned",
        )
        with self.assertRaises(errors.ReviewerError) as ctx:
            findings.resolve_rule_id(
                "other/cross-prompt", rule_ids, pruned_ids, prompt_id="s"
            )
        self.assertEqual(ctx.exception.code, "unknown_rule")

        na_risks, _ = findings.parse_respond_input(
            "risk:\n  r1:\n    level: n/a\n",
            prompt_id="s",
            rule_ids=rule_ids,
            pruned_rule_ids=pruned_ids,
            files_by_path={},
        )
        self.assertEqual(na_risks["s/r1"].level, suite.RiskLevel.NOT_APPLICABLE)
        self.assertEqual(na_risks["s/r1"].evidence, "Evaluated in diff.")

        with self.assertRaises(errors.ReviewerError) as ctx:
            findings.parse_respond_input(
                "risk:\n  r1:\n    level: 'low:typo'\n    evidence: ev\n",
                prompt_id="s",
                rule_ids=rule_ids,
                pruned_rule_ids=pruned_ids,
                files_by_path={},
            )
        self.assertEqual(ctx.exception.code, "invalid_risk_level")

        # Non-string YAML keys under `risk:` are rejected by schema.
        with self.assertRaisesRegex(ValueError, "Schema validation failed"):
            findings.parse_respond_input(
                "risk:\n  1:\n    level: low\n",
                prompt_id="s",
                rule_ids=rule_ids,
                pruned_rule_ids=pruned_ids,
                files_by_path={},
            )

        # Duplicate normalized risk rule IDs (short + qualified) are rejected.
        with self.assertRaises(errors.ReviewerError) as ctx:
            findings.parse_respond_input(
                "risk:\n  r1:\n    level: high\n  s/r1:\n    level: low\n",
                prompt_id="s",
                rule_ids=rule_ids,
                pruned_rule_ids=pruned_ids,
                files_by_path={},
            )
        self.assertEqual(ctx.exception.code, "duplicate_risk")

        del_diff = diff.FileDiff(
            path="a.cc",
            added_lines=(),
            removed_lines=("old",),
            raw_diff=(
                "diff --git a/a.cc b/a.cc\n--- a/a.cc\n+++ b/a.cc\n"
                "@@ -1,1 +0,0 @@\n-old\n"
            ),
        )
        with self.assertRaises(errors.ReviewerError) as ctx:
            findings.require_line_in_diff(del_diff, "a.cc", 1, label="Line 1")
        self.assertIn("deletion-only", ctx.exception.hint)

        empty_raw = diff.FileDiff(
            path="a.cc", added_lines=(), removed_lines=(), raw_diff=""
        )
        with self.assertRaises(errors.ReviewerError) as ctx:
            findings.require_line_in_diff(empty_raw, "a.cc", 1, label="Line 1")
        self.assertEqual(ctx.exception.code, "line_not_in_diff")

        add_diff = diff.parse_unified_diff(
            "diff --git a/pw/x.cc b/pw/x.cc\n--- a/pw/x.cc\n+++ b/pw/x.cc\n"
            "@@ -1,1 +1,2 @@\n a\n+b\n"
        )[0]
        files_map = {"pw/x.cc": add_diff}
        for prefixed in (
            "a/pw/x.cc",
            "b/pw/x.cc",
            "./pw/x.cc",
            "COMMIT_EDITMSG",
        ):
            with self.subTest(prefixed=prefixed):
                _, by_rule = findings.parse_respond_input(
                    f"findings:\n  - rule: r1\n    file: {prefixed}\n"
                    "    line: 2\n    severity: nit\n    issue: Issue\n",
                    prompt_id="s",
                    rule_ids=rule_ids,
                    pruned_rule_ids=pruned_ids,
                    files_by_path=files_map,
                )
                expected_file = (
                    "COMMIT_EDITMSG"
                    if prefixed == "COMMIT_EDITMSG"
                    else "pw/x.cc"
                )
                self.assertEqual(by_rule["s/r1"][0].file, expected_file)

        bad_yaml_cases: tuple[tuple[str, str], ...] = (
            (
                "file: ../escape.cc\n    line: 1\n"
                "    severity: nit\n    issue: x",
                "invalid_finding_file",
            ),
            (
                "file: pw/x.cc\n    line: 2\n    severity: bogus\n    issue: x",
                "invalid_severity",
            ),
            (
                "file: pw/x.cc\n    line: 2\n    severity: nit\n"
                "    scope: bad\n    issue: x",
                "invalid_scope",
            ),
        )
        for fields_yaml, expected_code in bad_yaml_cases:
            with self.subTest(expected_code=expected_code):
                with self.assertRaises(errors.ReviewerError) as ctx:
                    findings.parse_respond_input(
                        f"findings:\n  - rule: r1\n    {fields_yaml}\n",
                        prompt_id="s",
                        rule_ids=rule_ids,
                        pruned_rule_ids=pruned_ids,
                        files_by_path=files_map,
                    )
                self.assertEqual(ctx.exception.code, expected_code)

        with self.assertRaisesRegex(ValueError, "Schema validation failed"):
            findings.parse_respond_input(
                "findings:\n  - rule: r1\n    file: pw/x.cc\n    line: 2\n"
                "    severity: nit\n    issue: '   '\n",
                prompt_id="s",
                rule_ids=rule_ids,
                pruned_rule_ids=pruned_ids,
                files_by_path=files_map,
            )

        # `build_rule_evaluations` edge cases: nit-only CONCERNS, pruned rule,
        # and risk rules always requiring an explicit `risk:` entry (even when
        # reporting findings).
        r_nit = suite.Rule("nit-rule", "s")
        r_risk_cls = suite.Rule("risk-cls", "s", risk_class=suite.RiskClass.API)
        r_rubric = suite.Rule(
            "rubric-rule",
            "s",
            rubric=suite.RiskRubric("na", "low", "med", "high"),
        )
        rules_map = {r.rule_id: r for r in (r_nit, r_risk_cls, r_rubric)}
        with self.assertRaises(errors.ReviewerError) as ctx:
            findings.build_rule_evaluations(
                (r_risk_cls.rule_id,), rules_map, {}, {}
            )
        self.assertEqual(ctx.exception.code, "missing_risk_evaluation")

        rubric_finding = (
            findings.RawFinding(
                file="pw/x.cc",
                line=2,
                severity=suite.Severity.BLOCKING,
                issue="Risky",
            ),
        )
        with self.assertRaises(errors.ReviewerError) as ctx:
            findings.build_rule_evaluations(
                (r_rubric.rule_id,),
                rules_map,
                {},
                {r_rubric.rule_id: rubric_finding},
            )
        self.assertEqual(ctx.exception.code, "missing_risk_evaluation")

        evals = findings.build_rule_evaluations(
            (r_nit.rule_id, r_rubric.rule_id),
            rules_map,
            {
                r_rubric.rule_id: findings.RiskEntry(
                    rule_id=r_rubric.rule_id,
                    level=suite.RiskLevel.LOW,
                    evidence="Low-risk code path.",
                )
            },
            {
                r_nit.rule_id: (
                    findings.RawFinding(
                        file="pw/x.cc",
                        line=2,
                        severity=suite.Severity.NIT,
                        issue="Minor",
                    ),
                ),
                "s/pruned": (
                    findings.RawFinding(
                        file="pw/x.cc",
                        line=2,
                        severity=suite.Severity.BLOCKING,
                        issue="Pruned rule finding.",
                    ),
                ),
                r_rubric.rule_id: rubric_finding,
            },
        )
        self.assertEqual(
            evals[r_nit.rule_id].status, findings.RuleStatus.CONCERNS
        )
        self.assertEqual(evals["s/pruned"].status, findings.RuleStatus.FAIL)
        self.assertEqual(len(evals["s/pruned"].findings), 1)
        self.assertEqual(
            evals[r_rubric.rule_id].risk_level, suite.RiskLevel.LOW
        )

        # Submitting a `risk:` entry on a non-risk rule fails closed.
        with self.assertRaises(errors.ReviewerError) as ctx:
            findings.build_rule_evaluations(
                (r_nit.rule_id,),
                {r_nit.rule_id: r_nit},
                {
                    r_nit.rule_id: findings.RiskEntry(
                        rule_id=r_nit.rule_id,
                        level=suite.RiskLevel.LOW,
                        evidence="Unexpected.",
                    )
                },
                {},
            )
        self.assertEqual(ctx.exception.code, "unexpected_risk_evaluation")

        # Empty string risk_class must fail rather than silently default None.
        with self.assertRaises(ValueError):
            suite.Rule.from_dict({"id": "bad-risk", "risk_class": ""})

        # Invalid evaluations must fail validation before serialization returns.
        with self.assertRaisesRegex(ValueError, "no findings"):
            findings.serialize_response_text(
                {
                    "s/r1": findings.RuleEvaluation(
                        status=findings.RuleStatus.FAIL,
                        evidence="No findings",
                    )
                }
            )


if __name__ == "__main__":
    unittest.main()
