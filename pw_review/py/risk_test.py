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
"""Unit tests for `pw_review.risk`."""

from __future__ import annotations

from collections.abc import Sequence
import contextlib
from dataclasses import asdict
import io
import json
import os
from pathlib import Path
import tempfile
import textwrap
import unittest
from unittest import mock

from pw_review import (
    diff,
    findings,
    plan,
    report,
    risk,
    run,
    suite,
    verifier,
)
from pw_review.cli import commands, main as cli, render

_KVS_FLASH_DIFF = textwrap.dedent(
    """\
    diff --git a/pw_kvs/flash_memory.cc b/pw_kvs/flash_memory.cc
    index 1111111..2222222 100644
    --- a/pw_kvs/flash_memory.cc
    +++ b/pw_kvs/flash_memory.cc
    @@ -10,3 +10,4 @@ namespace pw::kvs {
     pw::Status FlashMemory::Write() {
    +  FlashPartition::Write(entry);
       return pw::OkStatus();
     }
    """
)


class RiskTest(unittest.TestCase):
    """Tests for `RISK.yaml` schema, base risk, and risk evaluation."""

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp_dir = Path(tmp.name)
        env_patch = mock.patch.dict(os.environ, {"PW_REVIEW_AI": "0"})
        env_patch.start()
        self.addCleanup(env_patch.stop)

    def _write_kvs_risk_yaml(
        self,
        *,
        min_risk: str = "low",
        binary_rubric: bool = False,
    ) -> Path:
        kvs_risk = self.tmp_dir / "pw_kvs/RISK.yaml"
        kvs_risk.parent.mkdir(parents=True, exist_ok=True)
        low_med = (
            ""
            if binary_rubric
            else (
                "          low: Log updates without control-flow changes.\n"
                "          medium: Refactoring preserving write-before-erase.\n"
            )
        )
        kvs_risk.write_text(
            textwrap.dedent(
                f"""\
                schema_version: 1
                suite_id: pw-kvs-risk
                title: pw_kvs Risk & Threat Model
                scope: ['**/*.cc', '**/*.h']
                exclude: ['**/*_test.cc']
                risk:
                  min_risk: {min_risk}
                  hard_block_globs: [public/pw_kvs/format.h, entry.cc]
                  owners: [pw-storage-reviewers@]
                sections:
                  - title: Data Integrity & Power-Loss Atomicity
                    risk_class: data
                    doc: https://pigweed.dev/pw_kvs/
                    rules:
                      - id: power-loss-write-atomicity
                        title: Preserve write-before-invalidate flash ordering
                        invariant: DATA-INV-1 write before erase.
                        triggers: ['\\bFlashPartition\\b', '\\bWrite\\b']
                        guidance: >-
                          Verify power-loss recovery after FlashPartition.
                        rubric:
                          na: Changes not touching flash write or erase paths.
                          high: Altering FlashPartition::Write/Erase sequencing.
                """
            )
            + low_med,
            encoding="utf-8",
        )
        return kvs_risk

    def _make_risk_suite(
        self,
        *,
        min_risk: str = "low",
        binary_rubric: bool = False,
    ) -> tuple[
        dict[str, suite.RiskPolicy],
        dict[str, diff.FileDiff],
        suite.Rule,
        dict[str, Sequence[suite.Rule]],
    ]:
        loaded = suite.load_suite(
            self._write_kvs_risk_yaml(
                min_risk=min_risk, binary_rubric=binary_rubric
            ),
            repo_root=self.tmp_dir,
        )
        rule = loaded.rules[0]
        assert loaded.risk is not None
        policies = {loaded.suite_id: loaded.risk}
        files = {d.path: d for d in diff.parse_unified_diff(_KVS_FLASH_DIFF)}
        active: dict[str, Sequence[suite.Rule]] = {loaded.suite_id: (rule,)}
        return policies, files, rule, active

    def test_load_risk_yaml_schema_and_glob_rooting(self) -> None:
        """Verifies `RISK.yaml` loading, relative globs, and round-trip."""
        risk_path = self._write_kvs_risk_yaml(min_risk="medium")
        loaded_suite = suite.load_suite(risk_path, repo_root=self.tmp_dir)
        self.assertIsNotNone(loaded_suite.risk)
        assert loaded_suite.risk is not None
        self.assertEqual(loaded_suite.risk.min_risk, suite.RiskLevel.MEDIUM)
        self.assertEqual(
            loaded_suite.risk.hard_block_globs,
            ("pw_kvs/public/pw_kvs/format.h", "pw_kvs/entry.cc"),
        )
        self.assertEqual(loaded_suite.risk.owners, ("pw-storage-reviewers@",))
        rule = loaded_suite.rules[0]
        self.assertEqual(rule.risk_class, suite.RiskClass.DATA)
        self.assertIsNotNone(rule.rubric)
        assert rule.rubric is not None
        self.assertFalse(rule.rubric.is_binary)
        self.assertEqual(suite.Rule.from_dict(asdict(rule)), rule)

    def test_load_risk_yaml_rejects_na_min_risk(self) -> None:
        """Verifies `min_risk: na` in `RISK.yaml` raises ValueError."""
        risk_path = self._write_kvs_risk_yaml(min_risk="na")
        with self.assertRaisesRegex(ValueError, r"risk\.min_risk"):
            suite.load_suite(risk_path, repo_root=self.tmp_dir)

    def test_load_risk_yaml_rejects_rubric_missing_high(self) -> None:
        """Verifies a rule rubric missing `high` raises ValueError."""
        risk_path = self._write_kvs_risk_yaml()
        raw_text = risk_path.read_text(encoding="utf-8")
        missing_high = "\n".join(
            line
            for line in raw_text.splitlines()
            if not line.strip().startswith("high:")
        )
        with self.assertRaisesRegex(
            ValueError, r"rubric: 'high' is a required property"
        ):
            suite.load_suite_from_text(missing_high)

    def test_parse_response_rejects_invalid_risk_level(self) -> None:
        """Verifies `risk_level: critical` in response raises ValueError."""
        bad_response = json.dumps(
            {
                "rules": {
                    "pw-kvs-risk/power-loss-write-atomicity": {
                        "status": "PASS",
                        "risk_level": "critical",
                        "evidence": "Checked FlashPartition::Write call site.",
                    }
                }
            }
        )
        with self.assertRaisesRegex(ValueError, r"risk_level.*critical"):
            findings.parse_response_from_text(bad_response)

    def test_compute_base_risk_evaluates_min_risk_and_owners(self) -> None:
        """Verifies min_risk, owners, and excluded/out-of-scope filtering."""
        risk_path = self._write_kvs_risk_yaml(min_risk="medium")
        loaded_suite = suite.load_suite(risk_path, repo_root=self.tmp_dir)
        assert loaded_suite.risk is not None
        policies = {loaded_suite.suite_id: loaded_suite.risk}

        normal_diffs = diff.parse_unified_diff(_KVS_FLASH_DIFF)
        base_risk = risk.compute_base_risk(policies, normal_diffs)
        self.assertEqual(base_risk.level, suite.RiskLevel.MEDIUM)
        self.assertEqual(base_risk.owners, ("pw-storage-reviewers@",))
        self.assertIn(
            "Suite `pw-kvs-risk` sets min_risk=medium.", base_risk.reasons
        )

        test_path = "pw_kvs/flash_memory_test.cc"
        unmatched_diffs = diff.parse_unified_diff(
            textwrap.dedent(
                f"""\
                diff --git a/{test_path} b/{test_path}
                index 1111111..2222222 100644
                --- a/{test_path}
                +++ b/{test_path}
                @@ -1,2 +1,3 @@
                 // test
                +int test_x = 0;
                diff --git a/pw_log/log.cc b/pw_log/log.cc
                index 1111111..2222222 100644
                --- a/pw_log/log.cc
                +++ b/pw_log/log.cc
                @@ -1,2 +1,3 @@
                 // log
                +int log_x = 0;
                """
            )
        )
        unmatched_base = risk.compute_base_risk(policies, unmatched_diffs)
        self.assertEqual(unmatched_base.level, suite.RiskLevel.LOW)
        self.assertEqual(unmatched_base.owners, ())
        self.assertEqual(unmatched_base.reasons, ())
        unmatched_eval = risk.evaluate_risk(
            policies,
            {d.path: d for d in unmatched_diffs},
            {},
            {},
            (),
        )
        assert unmatched_eval is not None
        self.assertEqual(unmatched_eval.overall_risk, suite.RiskLevel.LOW)
        self.assertIsNone(
            risk.evaluate_risk(
                {},
                {d.path: d for d in unmatched_diffs},
                {},
                {},
                (),
            )
        )

    def test_compute_base_risk_escalation_signals(self) -> None:
        """Verifies base risk escalation for hard-block and governance paths."""
        risk_path = self._write_kvs_risk_yaml(min_risk="medium")
        loaded_suite = suite.load_suite(risk_path, repo_root=self.tmp_dir)
        assert loaded_suite.risk is not None
        policies = {loaded_suite.suite_id: loaded_suite.risk}

        hard_block_diff = diff.parse_unified_diff(
            textwrap.dedent(
                """\
                diff --git a/pw_kvs/entry.cc b/pw_kvs/entry.cc
                index 1111111..2222222 100644
                --- a/pw_kvs/entry.cc
                +++ b/pw_kvs/entry.cc
                @@ -1,2 +1,3 @@
                 // entry
                +int x = 0;
                """
            )
        )
        hb_base = risk.compute_base_risk(policies, hard_block_diff)
        self.assertEqual(hb_base.level, suite.RiskLevel.HIGH)
        self.assertIn(
            "Hard-block path `pw_kvs/entry.cc` matched in "
            "`pw-kvs-risk` -> HIGH.",
            hb_base.reasons,
        )

        gov_diff = diff.parse_unified_diff(
            textwrap.dedent(
                """\
                diff --git a/RISK.yaml b/RISK.yaml
                index 1111111..2222222 100644
                --- a/RISK.yaml
                +++ b/RISK.yaml
                @@ -1,2 +1,3 @@
                 schema_version: 1
                +# comment
                """
            )
        )
        gov_base = risk.compute_base_risk({}, gov_diff)
        self.assertEqual(gov_base.level, suite.RiskLevel.MEDIUM)
        self.assertIn(
            "Governance/review policy modified (`RISK.yaml`) "
            "-> at least MEDIUM.",
            gov_base.reasons,
        )

        suite_path = "pw_review/suites/pw_cpp_core.yaml"
        suite_diff = diff.parse_unified_diff(
            f"diff --git a/{suite_path} b/{suite_path}\n"
            "index 1111111..2222222 100644\n"
            f"--- a/{suite_path}\n"
            f"+++ b/{suite_path}\n"
            "@@ -1,2 +1,3 @@\n"
            " schema_version: 1\n"
            "+# comment\n"
        )
        suite_base = risk.compute_base_risk({}, suite_diff)
        self.assertEqual(suite_base.level, suite.RiskLevel.MEDIUM)
        self.assertIn(
            f"Governance/review policy modified (`{suite_path}`) "
            "-> at least MEDIUM.",
            suite_base.reasons,
        )

    def test_evaluate_risk_missing_response(self) -> None:
        """Verifies a missing rule evaluation escalates risk to HIGH."""
        policies, files, _, active = self._make_risk_suite()
        missing = risk.evaluate_risk(policies, files, active, {}, ())
        assert missing is not None
        self.assertEqual(missing.overall_risk, suite.RiskLevel.HIGH)

    def test_evaluate_risk_fail_status(self) -> None:
        """Verifies post-verifier FIX_NOW escalates; refuted FAIL does not."""
        policies, files, rule, active = self._make_risk_suite()
        fail_eval = {
            "pw-kvs-risk": {
                rule.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.FAIL,
                    evidence="Broken invariant.",
                )
            }
        }
        failed = risk.evaluate_risk(policies, files, active, fail_eval, ())
        assert failed is not None
        self.assertEqual(failed.overall_risk, suite.RiskLevel.HIGH)

        low_fail_eval = {
            "pw-kvs-risk": {
                rule.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.FAIL,
                    evidence="Broken invariant with low grade.",
                    risk_level=suite.RiskLevel.LOW,
                )
            }
        }
        fix_now_finding = findings.Finding(
            id="F01",
            rule_id=rule.rule_id,
            file="pw_kvs/flash.cc",
            line=10,
            severity=suite.Severity.BLOCKING,
            category=suite.Category.BUG,
            disposition=findings.Disposition.FIX_NOW,
            issue="Confirmed issue.",
        )
        low_failed = risk.evaluate_risk(
            policies, files, active, low_fail_eval, (fix_now_finding,)
        )
        assert low_failed is not None
        self.assertEqual(low_failed.rule_risks[0].level, suite.RiskLevel.HIGH)
        self.assertEqual(low_failed.overall_risk, suite.RiskLevel.HIGH)

        # Pass-2 REFUTED or nit findings must not leave risk escalated
        # solely because Pass-1 recorded RuleStatus.FAIL.
        na_fail_eval = {
            "pw-kvs-risk": {
                rule.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.FAIL,
                    evidence="Refuted Pass-1 suspicion | detail\nline2",
                    risk_level=suite.RiskLevel.NOT_APPLICABLE,
                )
            }
        }
        for disp in (findings.Disposition.REFUTED, findings.Disposition.NIT):
            with self.subTest(disposition=disp):
                dismissed = findings.Finding(
                    id="F01",
                    rule_id=rule.rule_id,
                    file="pw_kvs/flash.cc",
                    line=10,
                    severity=suite.Severity.NIT,
                    category=suite.Category.BUG,
                    disposition=disp,
                    issue="Dismissed.",
                )
                assessed = risk.evaluate_risk(
                    policies, files, active, na_fail_eval, (dismissed,)
                )
                assert assessed is not None
                self.assertEqual(
                    assessed.rule_risks[0].level, suite.RiskLevel.NOT_APPLICABLE
                )
                self.assertEqual(assessed.overall_risk, suite.RiskLevel.LOW)
                scorecard_md = "\n".join(report.render_risk_scorecard(assessed))
                self.assertIn(plan.DATA_BOUNDARY_NOTICE, scorecard_md)
                self.assertIn(
                    r"Refuted Pass-1 suspicion \| detail line2 |", scorecard_md
                )

    def test_evaluate_risk_concerns_status(self) -> None:
        """Verifies CONCERNS without risk_level resolves to MEDIUM."""
        policies, files, rule, active = self._make_risk_suite()
        concerns_eval = {
            "pw-kvs-risk": {
                rule.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.CONCERNS,
                    evidence="Minor concern.",
                )
            }
        }
        concerned = risk.evaluate_risk(
            policies, files, active, concerns_eval, ()
        )
        assert concerned is not None
        self.assertEqual(concerned.overall_risk, suite.RiskLevel.MEDIUM)

    def test_evaluate_risk_missing_risk_level_fails_closed(self) -> None:
        """Verifies PASS without risk_level escalates to HIGH."""
        policies, files, rule, active = self._make_risk_suite()
        missing_level_eval = {
            "pw-kvs-risk": {
                rule.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.PASS,
                    evidence="Checked.",
                )
            }
        }
        escalated = risk.evaluate_risk(
            policies, files, active, missing_level_eval, ()
        )
        assert escalated is not None
        self.assertEqual(escalated.rule_risks[0].level, suite.RiskLevel.HIGH)
        self.assertEqual(escalated.overall_risk, suite.RiskLevel.HIGH)
        self.assertIn(
            f"Missing risk_level for risk rule `{rule.rule_id}` -> HIGH.",
            escalated.reasons,
        )

    def test_evaluate_risk_fix_now_finding(self) -> None:
        """Verifies FIX_NOW escalates to HIGH even with a low risk_level."""
        policies, files, rule, active = self._make_risk_suite()
        pass_eval = {
            "pw-kvs-risk": {
                rule.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.PASS,
                    evidence="Checked.",
                    risk_level=suite.RiskLevel.LOW,
                )
            }
        }
        fix_now_finding = findings.Finding(
            id="F01",
            rule_id=rule.rule_id,
            file="pw_kvs/flash_memory.cc",
            line=11,
            disposition=findings.Disposition.FIX_NOW,
        )
        with_fix_now = risk.evaluate_risk(
            policies, files, active, pass_eval, (fix_now_finding,)
        )
        assert with_fix_now is not None
        self.assertEqual(with_fix_now.rule_risks[0].level, suite.RiskLevel.HIGH)
        self.assertEqual(with_fix_now.overall_risk, suite.RiskLevel.HIGH)

    def test_evaluate_risk_four_tier_rubric_medium(self) -> None:
        """Verifies a four-tier rubric preserves MEDIUM without escalation."""
        policies, files, rule, active = self._make_risk_suite()
        med_eval = {
            "pw-kvs-risk": {
                rule.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.PASS,
                    evidence="Refactored helper.",
                    risk_level=suite.RiskLevel.MEDIUM,
                )
            }
        }
        med_res = risk.evaluate_risk(policies, files, active, med_eval, ())
        assert med_res is not None
        self.assertEqual(med_res.overall_risk, suite.RiskLevel.MEDIUM)

    def test_evaluate_risk_binary_rubric_na(self) -> None:
        """Verifies a binary rubric preserves NOT_APPLICABLE on na."""
        policies, files, bin_rule, active = self._make_risk_suite(
            binary_rubric=True
        )
        na_eval = {
            "pw-kvs-risk": {
                bin_rule.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.PASS,
                    evidence="Untouched.",
                    risk_level=suite.RiskLevel.NOT_APPLICABLE,
                )
            }
        }
        na_res = risk.evaluate_risk(policies, files, active, na_eval, ())
        assert na_res is not None
        self.assertEqual(
            na_res.rule_risks[0].level, suite.RiskLevel.NOT_APPLICABLE
        )
        self.assertEqual(na_res.overall_risk, suite.RiskLevel.LOW)

    def test_evaluate_risk_aggregates_multiple_rules_and_policies(self) -> None:
        """Verifies max-rank class aggregation, policy merging, and floor."""
        policies = {
            "pw-kvs-risk": suite.RiskPolicy(
                min_risk=suite.RiskLevel.MEDIUM,
                owners=("pw-storage@", "pw-core@"),
                scope=("pw_kvs/**",),
            ),
            "pw-sec-risk": suite.RiskPolicy(
                min_risk=suite.RiskLevel.LOW,
                owners=("pw-core@", "pw-sec@"),
                scope=("pw_kvs/**",),
            ),
        }
        files = {d.path: d for d in diff.parse_unified_diff(_KVS_FLASH_DIFF)}
        r_data_low = suite.Rule(
            "data-a", "pw-kvs-risk", risk_class=suite.RiskClass.DATA
        )
        r_data_high = suite.Rule(
            "data-b", "pw-kvs-risk", risk_class=suite.RiskClass.DATA
        )
        r_api_low = suite.Rule(
            "api-a", "pw-sec-risk", risk_class=suite.RiskClass.API
        )
        active: dict[str, Sequence[suite.Rule]] = {
            "pw-kvs-risk": (r_data_low, r_data_high),
            "pw-sec-risk": (r_api_low,),
        }
        mixed_evals = {
            "pw-kvs-risk": {
                r_data_low.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.PASS,
                    evidence="Low data risk.",
                    risk_level=suite.RiskLevel.LOW,
                ),
                r_data_high.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.PASS,
                    evidence="High data risk.",
                    risk_level=suite.RiskLevel.HIGH,
                ),
            },
            "pw-sec-risk": {
                r_api_low.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.PASS,
                    evidence="Low API risk.",
                    risk_level=suite.RiskLevel.LOW,
                ),
            },
        }
        mixed = risk.evaluate_risk(policies, files, active, mixed_evals, ())
        assert mixed is not None
        self.assertEqual(mixed.base_risk, suite.RiskLevel.MEDIUM)
        self.assertEqual(mixed.owners, ("pw-storage@", "pw-core@", "pw-sec@"))
        self.assertEqual(
            mixed.class_levels,
            {
                suite.RiskClass.DATA: suite.RiskLevel.HIGH,
                suite.RiskClass.API: suite.RiskLevel.LOW,
            },
        )
        self.assertEqual(mixed.overall_risk, suite.RiskLevel.HIGH)

        # Monotonic floor: all-LOW rules never drop overall_risk below base.
        low_evals = {
            "pw-kvs-risk": {
                r_data_low.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.PASS,
                    evidence="Low.",
                    risk_level=suite.RiskLevel.LOW,
                ),
                r_data_high.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.PASS,
                    evidence="NA.",
                    risk_level=suite.RiskLevel.NOT_APPLICABLE,
                ),
            },
            "pw-sec-risk": {
                r_api_low.rule_id: findings.RuleEvaluation(
                    status=findings.RuleStatus.PASS,
                    evidence="Low.",
                    risk_level=suite.RiskLevel.LOW,
                ),
            },
        }
        floored = risk.evaluate_risk(policies, files, active, low_evals, ())
        assert floored is not None
        self.assertEqual(
            floored.class_levels,
            {
                suite.RiskClass.DATA: suite.RiskLevel.LOW,
                suite.RiskClass.API: suite.RiskLevel.LOW,
            },
        )
        self.assertEqual(floored.overall_risk, suite.RiskLevel.MEDIUM)

    def test_risk_prompt_rendering_and_report_scorecard(self) -> None:
        """Verifies prompt rendering, binary escalation, and CLI output."""
        risk_path = self._write_kvs_risk_yaml(
            min_risk="low", binary_rubric=True
        )
        loaded_suite = suite.load_suite(risk_path, repo_root=self.tmp_dir)
        rule = loaded_suite.rules[0]
        assert rule.rubric is not None
        self.assertTrue(rule.rubric.is_binary)

        out_dir = self.tmp_dir / "review_out"
        review_plan = plan.create_review_plan(
            suites=[loaded_suite],
            diff_text=_KVS_FLASH_DIFF,
            commit_message="pw_kvs: Write flash entry",
            repo_root=self.tmp_dir,
            patch_path=out_dir / "target.patch",
        )
        run_dir, _ = run.RunDir.create(
            out_dir, review_plan, diff_text=_KVS_FLASH_DIFF
        )
        self.assertEqual(run_dir.load_manifest().plan, review_plan)
        prompt_md = run_dir.prompt_path("pw-kvs-risk").read_text(
            encoding="utf-8"
        )
        self.assertIn("risk_class: DATA", prompt_md)
        self.assertIn("**Invariant:**", prompt_md)
        self.assertIn("**Rubric (`high`):**", prompt_md)
        self.assertIn("pw-kvs-risk/power-loss-write-atomicity:", prompt_md)
        self.assertIn("level: na | low | medium | high", prompt_md)

        verifier_md = verifier.render_verifier_prompt(
            (
                findings.Finding(
                    id="F01",
                    rule_id=rule.rule_id,
                    file="pw_kvs/flash_memory.cc",
                    line=11,
                    issue="Write order violation.",
                ),
            ),
            review_plan.rules_by_id,
            review_plan.files_by_path,
            repo_root=self.tmp_dir,
            patch_path=run_dir.verifier_patch_path,
        )
        self.assertIn(
            "- **Rule Invariant:** DATA-INV-1 write before erase.",
            verifier_md.markdown,
        )

        run_dir.response_path("pw-kvs-risk").write_text(
            json.dumps(
                {
                    "rules": {
                        "pw-kvs-risk/power-loss-write-atomicity": {
                            "status": "PASS",
                            "risk_level": "low",
                            "evidence": (
                                "Touched FlashPartition::Write call site."
                            ),
                        }
                    }
                }
            ),
            encoding="utf-8",
        )
        review_report = run_dir.evaluate_report()
        assert review_report.risk_assessment is not None
        self.assertEqual(
            review_report.risk_assessment.overall_risk, suite.RiskLevel.HIGH
        )
        self.assertEqual(
            review_report.risk_assessment.class_levels[suite.RiskClass.DATA],
            suite.RiskLevel.HIGH,
        )
        report_md = run_dir.report_md_path.read_text(encoding="utf-8")
        self.assertIn("- **Overall Risk:** `HIGH`", report_md)
        self.assertIn("- **Base Risk:** `LOW`", report_md)
        self.assertIn("- **Owners:** `pw-storage-reviewers@`", report_md)
        self.assertIn("## Risk Scorecard", report_md)

        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = cli.main(["report", "--out-dir", str(out_dir)])
        self.assertEqual(rc, 0)
        self.assertIn("- **Overall Risk:** `HIGH`", buf.getvalue())

        agent_buf = io.StringIO()
        with contextlib.redirect_stdout(agent_buf):
            rc = cli.main(["report", "--agent", "--out-dir", str(out_dir)])
        self.assertEqual(rc, 0)
        self.assertIn("overall_risk: high\n", agent_buf.getvalue())
        self.assertIn("## risk scorecard", agent_buf.getvalue())
        saved_report = json.loads(
            run_dir.report_json_path.read_text(encoding="utf-8")
        )
        self.assertEqual(
            saved_report["risk_assessment"]["overall_risk"],
            "high",
        )

    def test_pruned_risk_rule_escalation_in_report(self) -> None:
        """Verifies a reported FAIL on a pruned risk rule escalates to HIGH."""
        loaded = suite.load_suite(
            self._write_kvs_risk_yaml(min_risk="low"),
            repo_root=self.tmp_dir,
        )
        pruned_rule = loaded.rules[0]
        active_rule = suite.Rule(
            id="style-rule",
            suite_id=loaded.suite_id,
            title="Active style rule",
            guidance="Check formatting.",
        )
        prompt = plan.ReviewPrompt(
            prompt_id=loaded.suite_id,
            title=loaded.title,
            rule_ids=(active_rule.rule_id,),
            pruned_rule_ids=(pruned_rule.rule_id,),
            file_paths=("pw_kvs/flash_memory.cc",),
        )
        assert loaded.risk is not None
        files = {d.path: d for d in diff.parse_unified_diff(_KVS_FLASH_DIFF)}
        review_plan = plan.ReviewPlan(
            repo_root=self.tmp_dir,
            base_ref="HEAD~1",
            patch_path=self.tmp_dir / "target.patch",
            commit_message="",
            prompts=(prompt,),
            rules_by_id={
                active_rule.rule_id: active_rule,
                pruned_rule.rule_id: pruned_rule,
            },
            files_by_path=files,
            risk_policies={loaded.suite_id: loaded.risk},
        )
        # Omitted pruned risk rule stays LOW (not treated as missing).
        base_report = report.create_review_report(
            review_plan,
            {
                loaded.suite_id: {
                    active_rule.rule_id: findings.RuleEvaluation(
                        status=findings.RuleStatus.PASS, evidence="Clean."
                    )
                }
            },
        )
        assert base_report.risk_assessment is not None
        self.assertEqual(
            base_report.risk_assessment.overall_risk, suite.RiskLevel.LOW
        )
        # Reported FAIL on the pruned risk rule escalates overall_risk to HIGH.
        escalated = report.create_review_report(
            review_plan,
            {
                loaded.suite_id: {
                    active_rule.rule_id: findings.RuleEvaluation(
                        status=findings.RuleStatus.PASS, evidence="Clean."
                    ),
                    pruned_rule.rule_id: findings.RuleEvaluation(
                        status=findings.RuleStatus.FAIL,
                        evidence="Broken write-before-erase ordering.",
                    ),
                }
            },
        )
        assert escalated.risk_assessment is not None
        self.assertEqual(
            escalated.risk_assessment.overall_risk, suite.RiskLevel.HIGH
        )

    def test_compute_base_risk_deleted_and_renamed_paths(self) -> None:
        """Verifies deleted and pure-renamed governance/hard-block files."""
        risk_path = self._write_kvs_risk_yaml(min_risk="low")
        loaded_suite = suite.load_suite(risk_path, repo_root=self.tmp_dir)
        assert loaded_suite.risk is not None
        policies = {loaded_suite.suite_id: loaded_suite.risk}

        del_gov = diff.parse_unified_diff(
            textwrap.dedent(
                """\
                diff --git a/RISK.yaml b/RISK.yaml
                deleted file mode 100644
                --- a/RISK.yaml
                +++ /dev/null
                @@ -1,1 +0,0 @@
                -schema_version: 1
                """
            )
        )
        del_gov_base = risk.compute_base_risk({}, del_gov)
        self.assertEqual(del_gov_base.level, suite.RiskLevel.MEDIUM)
        self.assertIn(
            "Governance/review policy modified (`RISK.yaml`) "
            "-> at least MEDIUM.",
            del_gov_base.reasons,
        )

        ren_gov = diff.parse_unified_diff(
            textwrap.dedent(
                """\
                diff --git a/RISK.yaml b/RISK.yaml.bak
                similarity index 100%
                rename from RISK.yaml
                rename to RISK.yaml.bak
                """
            )
        )
        ren_gov_base = risk.compute_base_risk({}, ren_gov)
        self.assertEqual(ren_gov_base.level, suite.RiskLevel.MEDIUM)
        self.assertIn(
            "Governance/review policy modified (`RISK.yaml`) "
            "-> at least MEDIUM.",
            ren_gov_base.reasons,
        )

        hdr = "pw_kvs/public/pw_kvs/format.h"
        del_hb = diff.parse_unified_diff(
            f"diff --git a/{hdr} b/{hdr}\n"
            "deleted file mode 100644\n"
            f"--- a/{hdr}\n"
            "+++ /dev/null\n"
            "@@ -1,1 +0,0 @@\n"
            "-#pragma once\n"
        )
        del_hb_base = risk.compute_base_risk(policies, del_hb)
        self.assertEqual(del_hb_base.level, suite.RiskLevel.HIGH)
        self.assertEqual(del_hb_base.owners, ("pw-storage-reviewers@",))

        ren_hb = diff.parse_unified_diff(
            textwrap.dedent(
                """\
                diff --git a/pw_kvs/entry.cc b/pw_kvs/entry_old.cc
                similarity index 100%
                rename from pw_kvs/entry.cc
                rename to pw_kvs/entry_old.cc
                """
            )
        )
        ren_hb_base = risk.compute_base_risk(policies, ren_hb)
        self.assertEqual(ren_hb_base.level, suite.RiskLevel.HIGH)
        self.assertEqual(ren_hb_base.owners, ("pw-storage-reviewers@",))

    def test_risk_edge_branches_and_scorecard_reasons(self) -> None:
        """Covers empty diff, hard-block outside scope, and scorecard text."""
        # Empty diff -> LOW.
        self.assertEqual(
            risk.compute_base_risk({}, ()).level, suite.RiskLevel.LOW
        )

        # Hard-block file outside `policy.scope` still escalates to HIGH.
        out_of_scope_policy = suite.RiskPolicy(
            min_risk=suite.RiskLevel.LOW,
            hard_block_globs=("pw_kvs/BUILD.bazel",),
            owners=("pw-storage-reviewers@",),
            scope=("pw_kvs/**/*.cc",),
            exclude=("**/*_test.cc",),
        )
        bazel_diff = diff.parse_unified_diff(
            textwrap.dedent(
                """\
                diff --git a/pw_kvs/BUILD.bazel b/pw_kvs/BUILD.bazel
                --- a/pw_kvs/BUILD.bazel
                +++ b/pw_kvs/BUILD.bazel
                @@ -1,1 +1,2 @@
                 # build
                +# edit
                """
            )
        )
        hb_out_of_scope = risk.compute_base_risk(
            {"pw-kvs-risk": out_of_scope_policy}, bazel_diff
        )
        self.assertEqual(hb_out_of_scope.level, suite.RiskLevel.HIGH)
        self.assertEqual(hb_out_of_scope.owners, ("pw-storage-reviewers@",))

        # Governance file with empty `risk_policies` yields MEDIUM assessment.
        gov_diff = diff.parse_unified_diff(
            textwrap.dedent(
                """\
                diff --git a/RISK.yaml b/RISK.yaml
                --- a/RISK.yaml
                +++ b/RISK.yaml
                @@ -1,1 +1,2 @@
                 schema_version: 1
                +# edit
                """
            )
        )[0]
        gov_assessment = risk.evaluate_risk(
            {}, {"RISK.yaml": gov_diff}, {}, {}, ()
        )
        assert gov_assessment is not None
        self.assertEqual(gov_assessment.overall_risk, suite.RiskLevel.MEDIUM)

        # Rubric-only rule with `risk_class=None` falls back to `RiskClass.REL`.
        rubric_only = suite.Rule(
            id="rubric-only",
            suite_id="s",
            rubric=suite.RiskRubric(
                na="Not applicable.",
                low="Low impact.",
                medium="Medium impact.",
                high="High impact.",
            ),
        )
        rel_assessment = risk.evaluate_risk(
            {},
            {},
            {"s": (rubric_only,)},
            {
                "s": {
                    rubric_only.rule_id: findings.RuleEvaluation(
                        status=findings.RuleStatus.PASS,
                        evidence="Minor edit.",
                        risk_level=suite.RiskLevel.LOW,
                    )
                }
            },
            (),
        )
        assert rel_assessment is not None
        self.assertEqual(
            rel_assessment.rule_risks[0].risk_class, suite.RiskClass.REL
        )

        # Plan & report renderers emit non-default `base_risk` and `reasons`.
        loaded = suite.load_suite(
            self._write_kvs_risk_yaml(min_risk="medium"),
            repo_root=self.tmp_dir,
        )
        out_dir = self.tmp_dir / "scorecard_out"
        review_plan = plan.create_review_plan(
            suites=[loaded],
            diff_text=_KVS_FLASH_DIFF,
            repo_root=self.tmp_dir,
            patch_path=out_dir / "target.patch",
        )
        run_dir, _ = run.RunDir.create(out_dir, review_plan)
        plan_res = commands.PlanResult(run_dir=run_dir, plan=review_plan)
        self.assertIn(
            "base_risk: medium\n",
            render.render_result(
                plan_res, mode=render.Mode.AGENT, show_all=False
            ),
        )
        self.assertIn(
            "base risk: MEDIUM",
            render.render_result(
                plan_res, mode=render.Mode.HUMAN, show_all=False
            ),
        )

        md_scorecard = "\n".join(report.render_risk_scorecard(gov_assessment))
        self.assertIn("- **Risk Reasons:**", md_scorecard)
        self.assertIn("Governance/review policy modified", md_scorecard)

        report_res = commands.ReportResult(
            run_dir=run_dir,
            report=report.ReviewReport(
                verdict=report.ReviewVerdict.PASS,
                risk_assessment=gov_assessment,
            ),
        )
        agent_report = render.render_result(
            report_res, mode=render.Mode.AGENT, show_all=False
        )
        self.assertIn(
            "- reason: Governance/review policy modified", agent_report
        )


if __name__ == "__main__":
    unittest.main()
