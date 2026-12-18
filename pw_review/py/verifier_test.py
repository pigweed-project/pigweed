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
"""Unit tests for `pw_review.verifier`."""

from __future__ import annotations

import json
import os
from pathlib import Path
import shlex
import unittest
from unittest import mock

from pw_review import diff, errors, findings, plan, suite, verifier


def _sample_finding(
    finding_id: str,
    *,
    line: int = 11,
    severity: suite.Severity = suite.Severity.SHOULD_FIX,
    disposition: findings.Disposition = findings.Disposition.FIX_NOW,
) -> findings.Finding:
    return findings.Finding(
        id=finding_id,
        rule_id="pw-cpp-core/no-dynamic-allocation",
        file="pw_kvs/flash_memory.cc",
        line=line,
        severity=severity,
        category=suite.Category.BUG,
        doc="https://pigweed.dev/style/",
        quote="Do not allocate on heap.",
        issue=f"Issue for {finding_id}.",
        suggestion="pw::Vector<int, 4> scratch;",
        disposition=disposition,
    )


class VerifierTest(unittest.TestCase):
    """Tests for verifier prompt rendering and verdict handling."""

    def test_parse_and_serialize_verifier_json_roundtrip(self) -> None:
        """Verifies JSON verifier parsing and pure serialization roundtrip."""
        verdict_payload = {
            "verdicts": {
                "F01": {
                    "decision": "CONFIRMED",
                    "reason": (
                        "CONFIRMED: heap allocation at flash_memory.cc:11"
                    ),
                    "severity": "blocking",
                    "anchor_line": 12,
                },
                "F02": {
                    "decision": "DUPLICATE",
                    "reason": "DUPLICATE: same allocation as F01",
                },
            }
        }
        json_text = json.dumps(verdict_payload)
        verdicts = verifier.parse_verifier_from_text(json_text)
        self.assertEqual(len(verdicts), 2)
        v1 = verdicts["F01"]
        self.assertEqual(v1.decision, verifier.VerifierDecision.CONFIRMED)
        self.assertEqual(v1.severity, suite.Severity.BLOCKING)
        self.assertEqual(v1.anchor_line, 12)
        self.assertEqual(
            verdicts["F02"].decision, verifier.VerifierDecision.DUPLICATE
        )

        serialized = verifier.serialize_verifier_text(verdicts)
        self.assertEqual(json.loads(serialized), verdict_payload)
        self.assertEqual(
            verifier.parse_verifier_from_text(serialized), verdicts
        )

    def test_parse_verifier_rejects_invalid_json_and_schema(self) -> None:
        """Verifies negative validation for malformed JSON and invalid enum."""
        with self.assertRaisesRegex(ValueError, "Invalid JSON syntax"):
            verifier.parse_verifier_from_text('{"verdicts": [unclosed')
        with self.assertRaisesRegex(ValueError, "Schema validation failed"):
            verifier.parse_verifier_from_text(
                json.dumps(
                    {
                        "verdicts": {
                            "F01": {"decision": "UNKNOWN", "reason": "x"}
                        }
                    }
                )
            )
        with self.assertRaisesRegex(ValueError, "Schema validation failed"):
            verifier.parse_verifier_from_text(
                json.dumps({"verdicts": {}, "extra": 1})
            )

    def test_apply_verifier_verdicts_all_decisions(self) -> None:
        """Verifies CONFIRMED (incl. nit downgrade), REFUTED, DUPLICATE, HD."""
        candidate_findings = [
            _sample_finding("F01", line=10),
            _sample_finding("F02", line=11),
            _sample_finding("F03", line=12),
            _sample_finding("F04", line=13),
            _sample_finding("F05", line=14),
            _sample_finding(
                "F06",
                line=15,
                severity=suite.Severity.NIT,
                disposition=findings.Disposition.NIT,
            ),
            _sample_finding(
                "F07",
                line=16,
                severity=suite.Severity.NIT,
                disposition=findings.Disposition.NIT,
            ),
            _sample_finding(
                "F08",
                line=17,
                severity=suite.Severity.NIT,
                disposition=findings.Disposition.NIT,
            ),
        ]
        verdicts = verifier.parse_verifier_from_text(
            json.dumps(
                {
                    "verdicts": {
                        "F01": {
                            "decision": "CONFIRMED",
                            "reason": "CONFIRMED: real issue at line 11",
                            "severity": "blocking",
                            "anchor_line": 11,
                        },
                        "F02": {
                            "decision": "CONFIRMED",
                            "severity": "nit",
                            "reason": "Minor style preference",
                        },
                        "F03": {
                            "decision": "REFUTED",
                            "reason": "SAFE_COUNTERFACTUAL: guarded by caller",
                        },
                        "F04": {
                            "decision": "DUPLICATE",
                            "reason": "DUPLICATE: Same root cause as F01",
                        },
                        "F05": {
                            "decision": "HUMAN_DECISION",
                            "reason": (
                                "Trade-off between API ergonomics and code size"
                            ),
                        },
                    }
                }
            )
        )
        updated = verifier.apply_verifier_verdicts(candidate_findings, verdicts)
        by_id = {f.id: f for f in updated}

        self.assertEqual(by_id["F01"].disposition, findings.Disposition.FIX_NOW)
        self.assertEqual(by_id["F01"].severity, suite.Severity.BLOCKING)
        self.assertEqual(by_id["F01"].line, 11)

        self.assertEqual(by_id["F02"].disposition, findings.Disposition.NIT)
        self.assertEqual(by_id["F02"].severity, suite.Severity.NIT)

        self.assertEqual(by_id["F03"].disposition, findings.Disposition.REFUTED)
        self.assertEqual(
            by_id["F04"].disposition, findings.Disposition.DUPLICATE
        )
        self.assertEqual(
            by_id["F04"].reason, "DUPLICATE: Same root cause as F01"
        )
        self.assertEqual(
            by_id["F05"].disposition, findings.Disposition.HUMAN_DECISION
        )
        self.assertEqual(by_id["F06"].disposition, findings.Disposition.NIT)

        budgeted = findings.apply_nit_budget(updated)
        b_by_id = {f.id: f for f in budgeted}
        self.assertEqual(b_by_id["F02"].disposition, findings.Disposition.NIT)
        self.assertEqual(b_by_id["F06"].disposition, findings.Disposition.NIT)
        self.assertEqual(b_by_id["F07"].disposition, findings.Disposition.NIT)
        self.assertEqual(
            b_by_id["F08"].disposition,
            findings.Disposition.SUPPRESSED_NIT_BUDGET,
        )

    def test_render_verifier_prompt_modes(self) -> None:
        """Verifies inline, candidate-scoped patch, and commit rendering."""
        rule = suite.Rule(
            id="bounds-check",
            suite_id="pw-rpc",
            section_title="Safety",
            section_overview="Every packet handler must validate bounds.",
            title="Check packet bounds",
            guidance="Verify buffer bounds.",
            severity=suite.Severity.BLOCKING,
            category=suite.Category.BUG,
            doc="https://pigweed.dev/pw_rpc/",
            quote="Always check bounds.",
        )
        file_diff = diff.FileDiff(
            path="pw_rpc/packet.cc",
            added_lines=("  return payload[21];",),
            removed_lines=(),
            raw_diff=(
                "diff --git a/pw_rpc/packet.cc b/pw_rpc/packet.cc\n"
                "--- a/pw_rpc/packet.cc\n"
                "+++ b/pw_rpc/packet.cc\n"
                "@@ -20,1 +20,2 @@\n"
                "+  return payload[21];"
            ),
        )
        unrelated_diff = diff.FileDiff(
            path="pw_rpc/unrelated.cc",
            added_lines=("  int ok = 1;",),
            removed_lines=(),
            raw_diff=(
                "diff --git a/pw_rpc/unrelated.cc b/pw_rpc/unrelated.cc\n"
                "--- a/pw_rpc/unrelated.cc\n"
                "+++ b/pw_rpc/unrelated.cc\n"
                "@@ -1,1 +1,2 @@\n"
                "+  int ok = 1;"
            ),
        )
        finding = findings.Finding(
            id="F01",
            rule_id=rule.rule_id,
            file="pw_rpc/packet.cc",
            line=21,
            doc=rule.doc,
            issue="Unchecked payload index.",
        )
        inlined = verifier.render_verifier_prompt(
            (finding,),
            {rule.rule_id: rule},
            {file_diff.path: file_diff, unrelated_diff.path: unrelated_diff},
            repo_root=Path("/repo"),
            commit_message="pw_rpc: Parse packet header",
        )
        self.assertFalse(inlined.uses_patch_file)
        self.assertIn(
            "# Second-Stage Finding Verification (finding-verifier)",
            inlined.markdown,
        )
        self.assertIn("[F01]", inlined.markdown)
        self.assertNotIn("Rule Quote:", inlined.markdown)
        self.assertIn("- **Rule Title:** Check packet bounds", inlined.markdown)
        self.assertIn(
            "- **Section Overview:** Every packet handler must validate "
            "bounds.",
            inlined.markdown,
        )
        self.assertIn(
            "- **Rule Guidance:** Verify buffer bounds.", inlined.markdown
        )
        self.assertIn("  20 +  return payload[21];", inlined.markdown)
        self.assertNotIn("pw_rpc/unrelated.cc", inlined.markdown)
        self.assertNotIn("- **Patch Path:**", inlined.markdown)

        verifier_patch = Path("/out/verifier.patch")
        with mock.patch.object(plan, "DEFAULT_MAX_PROMPT_LINES", 10):
            pointer = verifier.render_verifier_prompt(
                (finding,),
                {rule.rule_id: rule},
                {
                    file_diff.path: file_diff,
                    unrelated_diff.path: unrelated_diff,
                },
                repo_root=Path("/repo"),
                commit_message="pw_rpc: Parse packet header",
                patch_path=verifier_patch,
            )
        self.assertTrue(pointer.uses_patch_file)
        self.assertIn("pw_rpc/packet.cc", pointer.patch_text)
        self.assertNotIn("pw_rpc/unrelated.cc", pointer.patch_text)
        self.assertIn(f"- **Patch Path:** `{verifier_patch}`", pointer.markdown)
        self.assertIn("changed lines, not inlined", pointer.markdown)

        commit_finding = findings.Finding(
            id="F01",
            rule_id=rule.rule_id,
            file="COMMIT_EDITMSG",
            line=1,
            issue="Missing why.",
        )
        commit_only = verifier.render_verifier_prompt(
            (commit_finding,), {rule.rule_id: rule}, repo_root=Path("/repo")
        )
        self.assertFalse(commit_only.uses_patch_file)
        self.assertNotIn("- **Patch Path:**", commit_only.markdown)
        self.assertNotIn("## Target Diff", commit_only.markdown)

        fenced_finding = findings.Finding(
            id="F01",
            rule_id=rule.rule_id,
            file="pw_rpc/packet.cc",
            line=20,
            issue="Contains ```triple``` ticks",
            suggestion="fix\n````\nline",
        )
        fenced_diff = diff.FileDiff(
            path="pw_rpc/packet.cc",
            added_lines=("  // ```fence",),
            removed_lines=(),
            raw_diff="@@ -1,0 +20,1 @@\n+  // ```fence\n",
        )
        spaced_out = Path("/out dir")
        with mock.patch.dict(
            os.environ, {"_PW_REVIEW_INVOCATION": "custom-review-cli"}
        ):
            hardened = verifier.render_verifier_prompt(
                (fenced_finding,),
                {rule.rule_id: rule},
                {fenced_diff.path: fenced_diff},
                repo_root=Path("/repo"),
                patch_path=spaced_out / "verifier.patch",
            )
        self.assertIn(f"> {plan.DATA_BOUNDARY_NOTICE}", hardened.markdown)
        self.assertIn(
            "  ````text\n  Contains ```triple``` ticks\n  ````",
            hardened.markdown,
        )
        self.assertIn(
            "  `````text\n  fix\n  ````\n  line\n  `````", hardened.markdown
        )
        self.assertIn("````diff\n", hardened.markdown)
        self.assertIn(
            "custom-review-cli verify "
            f"--out-dir {shlex.quote(str(spaced_out))} --input -",
            hardened.markdown,
        )

    def test_parse_verdict_validation_and_serialization(self) -> None:
        """Verifies verdict input parsing, validation, and serialization."""
        parsed = verifier.parse_verify_input(
            "verdicts:\n  f01:\n    decision: confirmed\n"
            "    reason: Verified.\n"
            "    severity: should_fix\n"
            '    anchor_line: "+12"\n'
        )
        self.assertEqual(list(parsed), ["F01"])
        verdict = parsed["F01"]
        self.assertEqual(verdict.decision, verifier.VerifierDecision.CONFIRMED)
        self.assertEqual(verdict.severity, suite.Severity.SHOULD_FIX)
        self.assertEqual(verdict.anchor_line, 12)

        bad_inputs: tuple[tuple[str, str], ...] = (
            (
                "verdicts:\n  F01: {decision: BOGUS, reason: x}\n",
                "invalid_decision",
            ),
            (
                "verdicts:\n"
                "  F01: {decision: CONFIRMED, reason: x, severity: bad}\n",
                "invalid_severity",
            ),
            (
                "verdicts:\n"
                "  F01: {decision: CONFIRMED, reason: x, anchor_line: 0}\n",
                "invalid_line_number",
            ),
            (
                "verdicts:\n"
                "  F01: {decision: CONFIRMED, reason: a}\n"
                "  f01: {decision: REFUTED, reason: b}\n",
                "duplicate_verdict",
            ),
        )
        for yaml_text, expected_code in bad_inputs:
            with self.subTest(expected_code=expected_code):
                with self.assertRaises(errors.ReviewerError) as ctx:
                    verifier.parse_verify_input(yaml_text)
                self.assertEqual(ctx.exception.code, expected_code)

        with self.assertRaisesRegex(ValueError, "Schema validation failed"):
            verifier.parse_verify_input(
                "verdicts:\n  F01: {decision: CONFIRMED, reason: '   '}\n"
            )

        with self.assertRaisesRegex(ValueError, "is not of type 'string'"):
            verifier.parse_verify_input(
                "verdicts:\n  1: {decision: CONFIRMED, reason: x}\n"
            )

        # Validate unknown_verdict_id and anchor_line diff-range check.
        file_diff = diff.parse_unified_diff(
            "diff --git a/pw_kvs/flash_memory.cc b/pw_kvs/flash_memory.cc\n"
            "--- a/pw_kvs/flash_memory.cc\n"
            "+++ b/pw_kvs/flash_memory.cc\n"
            "@@ -10,1 +10,2 @@\n a\n+b\n"
        )[0]
        candidate_files = {"F01": "pw_kvs/flash_memory.cc"}
        with self.assertRaises(errors.ReviewerError) as ctx:
            verifier.validate_and_build_verdicts(
                {
                    "F01": verdict,
                    "F02": verifier.VerifierVerdict(
                        verifier.VerifierDecision.REFUTED, "Extra"
                    ),
                },
                candidate_files=candidate_files,
            )
        self.assertEqual(ctx.exception.code, "unknown_verdict_id")

        with self.assertRaises(errors.ReviewerError) as ctx:
            verifier.validate_and_build_verdicts(
                {
                    "F01": verifier.VerifierVerdict(
                        verifier.VerifierDecision.CONFIRMED,
                        "Bad anchor",
                        anchor_line=99,
                    )
                },
                candidate_files=candidate_files,
                files_by_path={file_diff.path: file_diff},
            )
        self.assertEqual(ctx.exception.code, "line_not_in_diff")

        with self.assertRaisesRegex(ValueError, "Schema validation failed"):
            verifier.serialize_verifier_text(
                {
                    "F01": verifier.VerifierVerdict(
                        verifier.VerifierDecision.CONFIRMED, "   "
                    )
                }
            )

        # CONFIRMED preserving severity vs overriding to NIT.
        confirmed = verifier.apply_verifier_verdicts(
            (_sample_finding("F01"), _sample_finding("F02")),
            {
                "F01": verifier.VerifierVerdict(
                    verifier.VerifierDecision.CONFIRMED, "Real"
                ),
                "F02": verifier.VerifierVerdict(
                    verifier.VerifierDecision.CONFIRMED,
                    "Nit only",
                    severity=suite.Severity.NIT,
                ),
            },
        )
        self.assertEqual(confirmed[0].severity, suite.Severity.SHOULD_FIX)
        self.assertEqual(confirmed[0].disposition, findings.Disposition.FIX_NOW)
        self.assertEqual(confirmed[1].disposition, findings.Disposition.NIT)

    def test_human_decision_caps_blocking_and_honors_lower_severity(
        self,
    ) -> None:
        """Verifies HUMAN_DECISION caps BLOCKING and respects lower severity."""
        candidates = (
            _sample_finding("F01", severity=suite.Severity.BLOCKING),
            _sample_finding("F02", severity=suite.Severity.BLOCKING),
            _sample_finding("F03", severity=suite.Severity.SHOULD_FIX),
        )
        updated = verifier.apply_verifier_verdicts(
            candidates,
            {
                "F01": verifier.VerifierVerdict(
                    verifier.VerifierDecision.HUMAN_DECISION,
                    "Genuine API trade-off",
                ),
                "F02": verifier.VerifierVerdict(
                    verifier.VerifierDecision.HUMAN_DECISION,
                    "Minor preference",
                    severity=suite.Severity.NIT,
                ),
                "F03": verifier.VerifierVerdict(
                    verifier.VerifierDecision.HUMAN_DECISION,
                    "Should not escalate to blocking",
                    severity=suite.Severity.BLOCKING,
                ),
            },
        )
        self.assertEqual(updated[0].severity, suite.Severity.SHOULD_FIX)
        self.assertEqual(updated[1].severity, suite.Severity.NIT)
        self.assertEqual(updated[2].severity, suite.Severity.SHOULD_FIX)
        for item in updated:
            self.assertEqual(
                item.disposition, findings.Disposition.HUMAN_DECISION
            )

    def test_apply_verdicts_and_missing_diff_files_fail_closed(self) -> None:
        """Verifies verdict mismatches and non-diff candidate files raise."""
        f1 = _sample_finding("F01")
        with self.assertRaisesRegex(ValueError, "Missing verifier verdict"):
            verifier.apply_verifier_verdicts((f1,), {})
        with self.assertRaisesRegex(ValueError, "Unknown or non-FIX_NOW"):
            verifier.apply_verifier_verdicts(
                (f1,),
                {
                    "F01": verifier.VerifierVerdict(
                        verifier.VerifierDecision.CONFIRMED, "ok"
                    ),
                    "F99": verifier.VerifierVerdict(
                        verifier.VerifierDecision.REFUTED, "extra"
                    ),
                },
            )
        missing_file_finding = findings.Finding(
            id="F01",
            rule_id="pw-cpp-core/no-dynamic-allocation",
            file="pw_kvs/not_in_diff.cc",
            line=11,
            severity=suite.Severity.BLOCKING,
            disposition=findings.Disposition.FIX_NOW,
        )
        other_files = {
            "pw_kvs/other.cc": diff.FileDiff("pw_kvs/other.cc", (), (), "")
        }
        with self.assertRaisesRegex(ValueError, "not in diff"):
            verifier.render_verifier_prompt(
                (missing_file_finding,),
                {},
                other_files,
                repo_root=Path("/repo"),
                patch_path=Path("/tmp/verifier.patch"),
            )
        with self.assertRaisesRegex(ValueError, "not in diff"):
            verifier.validate_and_build_verdicts(
                {
                    "F01": verifier.VerifierVerdict(
                        verifier.VerifierDecision.CONFIRMED,
                        "ok",
                        anchor_line=11,
                    )
                },
                candidate_files={"F01": "pw_kvs/not_in_diff.cc"},
                files_by_path=other_files,
            )


if __name__ == "__main__":
    unittest.main()
