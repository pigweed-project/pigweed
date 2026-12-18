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
"""Unit tests for `pw_review.run`."""

from __future__ import annotations

from collections.abc import Iterator
import contextlib
import copy
from pathlib import Path
import tempfile
import textwrap
from typing import Any
import unittest
from unittest import mock

from pw_review import errors, findings, plan, report, run, suite, verifier

_SAMPLE_DIFF = textwrap.dedent(
    """\
    diff --git a/pw_kvs/flash_memory.cc b/pw_kvs/flash_memory.cc
    index 1111111..2222222 100644
    --- a/pw_kvs/flash_memory.cc
    +++ b/pw_kvs/flash_memory.cc
    @@ -10,3 +10,4 @@ namespace pw::kvs {
     pw::Status FlashMemory::Write() {
    +  std::vector<int> scratch;
       return pw::OkStatus();
     }
    """
)


class RunDirTest(unittest.TestCase):
    """Tests for `RunDir` and `RunManifest` lifecycle."""

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp_dir = Path(tmp.name)
        self.suite = suite.load_suite_from_text(
            textwrap.dedent(
                """\
                schema_version: 1
                suite_id: pw-cpp-core
                title: C++ Suite
                scope:
                  - '**/*.cc'
                sections:
                  - title: Memory
                    rules:
                      - id: no-dynamic-allocation
                        title: Disallow heap allocations
                        triggers:
                          - 'std::vector'
                        guidance: Use fixed-capacity containers instead.
                        doc: https://pigweed.dev/style/
                """
            )
        )

    def _create_sample_run(self, name: str = "run_out") -> run.RunDir:
        out_dir = self.tmp_dir / name
        review_plan = plan.create_review_plan(
            suites=[self.suite],
            diff_text=_SAMPLE_DIFF,
            commit_message="pw_kvs: Add scratch vector",
            repo_root=self.tmp_dir,
            base_ref="origin/main",
            patch_path=out_dir / "target.patch",
        )
        with mock.patch.object(plan, "DEFAULT_MAX_PROMPT_LINES", 10):
            run_dir, _ = run.RunDir.create(
                out_dir, review_plan, diff_text=_SAMPLE_DIFF
            )
        return run_dir

    # Why: astroid misinfers RunDir.create @classmethod tuple return via helper.
    # pylint: disable=no-member
    def test_create_roundtrip_and_refuses_existing_manifest(self) -> None:
        """Verifies RunDir.create writes artifacts and refuses reuse."""
        run_dir = self._create_sample_run()
        manifest = run_dir.load_manifest()
        self.assertEqual(manifest.phase, run.RunPhase.PLANNED)
        self.assertTrue(run_dir.target_patch_path.is_file())
        self.assertTrue(run_dir.prompt_path("pw-cpp-core").is_file())
        self.assertTrue(run_dir.prompt_patch_path("pw-cpp-core").is_file())
        self.assertTrue(run_dir.manifest_path.is_file())

        with self.assertRaises(errors.ReviewerError) as ctx:
            run.RunDir.create(
                run_dir.root, manifest.plan, diff_text=_SAMPLE_DIFF
            )
        self.assertEqual(ctx.exception.code, "manifest_already_exists")

    def test_pass1_lifecycle_and_complete_idempotence(self) -> None:
        """Verifies PLANNED -> COMPLETE transition when 0 FIX_NOW."""
        run_dir = self._create_sample_run("lifecycle_clean")
        incomplete = run_dir.evaluate_report()
        self.assertEqual(
            incomplete.verdict, report.ReviewVerdict.INCOMPLETE_CHECKLIST
        )
        self.assertEqual(run_dir.load_manifest().phase, run.RunPhase.PLANNED)
        self.assertFalse(run_dir.report_json_path.exists())
        self.assertFalse(run_dir.report_md_path.exists())

        with self.assertRaises(errors.ReviewerError) as ctx:
            run_dir.record_verdicts(
                {
                    "F01": verifier.VerifierVerdict(
                        verifier.VerifierDecision.CONFIRMED, "Too early"
                    )
                }
            )
        self.assertEqual(ctx.exception.code, "verifier_prompt_not_found")

        pass_evals = {
            "pw-cpp-core/no-dynamic-allocation": findings.RuleEvaluation(
                status=findings.RuleStatus.PASS,
                evidence="Verified.",
            )
        }
        run_dir.record_response("pw-cpp-core", pass_evals)
        self.assertEqual(run_dir.load_manifest().phase, run.RunPhase.PLANNED)

        final_report = run_dir.evaluate_report()
        self.assertEqual(final_report.verdict, report.ReviewVerdict.PASS)
        manifest = run_dir.load_manifest()
        self.assertEqual(manifest.phase, run.RunPhase.COMPLETE)
        self.assertIsNone(manifest.verification)
        self.assertIsNotNone(manifest.report)
        assert manifest.report is not None
        self.assertEqual(manifest.report.verdict, report.ReviewVerdict.PASS)
        self.assertEqual(manifest.report.markdown_file, "report.md")
        self.assertTrue(run_dir.report_json_path.is_file())
        self.assertTrue(run_dir.report_md_path.is_file())

        # Re-running evaluate_report in COMPLETE is read-only & idempotent.
        run_dir.report_md_path.write_text("sentinel\n", encoding="utf-8")
        reloaded_report = run_dir.evaluate_report()
        self.assertEqual(reloaded_report, final_report)
        self.assertEqual(
            run_dir.report_md_path.read_text(encoding="utf-8"), "sentinel\n"
        )

        # Recording responses or verdicts after COMPLETE is refused.
        with self.assertRaises(errors.ReviewerError) as ctx:
            run_dir.record_response("pw-cpp-core", pass_evals)
        self.assertEqual(ctx.exception.code, "run_already_complete")
        with self.assertRaises(errors.ReviewerError) as ctx:
            run_dir.record_verdicts({})
        self.assertEqual(ctx.exception.code, "run_already_complete")

    def test_pass2_state_machine_and_respond_freeze(self) -> None:
        """Verifies PLANNED -> VERIFYING -> VERIFIED -> COMPLETE lifecycle."""
        run_dir = self._create_sample_run("lifecycle_pass2")
        fail_evals = {
            "pw-cpp-core/no-dynamic-allocation": findings.RuleEvaluation(
                status=findings.RuleStatus.FAIL,
                evidence="Line 11 allocates std::vector.",
                findings=(
                    findings.RawFinding(
                        file="pw_kvs/flash_memory.cc",
                        line=11,
                        severity=suite.Severity.BLOCKING,
                        issue="Heap allocation.",
                    ),
                ),
            )
        }
        run_dir.record_response("pw-cpp-core", fail_evals)

        with mock.patch.object(plan, "DEFAULT_MAX_PROMPT_LINES", 10):
            pending = run_dir.evaluate_report()
        self.assertEqual(
            pending.verdict, report.ReviewVerdict.PENDING_VERIFICATION
        )
        self.assertEqual(
            pending.pending_verifier_prompt, run_dir.verifier_prompt_path
        )
        self.assertTrue(run_dir.verifier_prompt_path.is_file())
        self.assertTrue(run_dir.verifier_patch_path.is_file())
        self.assertFalse(run_dir.report_json_path.exists())
        self.assertFalse(run_dir.report_md_path.exists())

        manifest = run_dir.load_manifest()
        self.assertEqual(manifest.phase, run.RunPhase.VERIFYING)
        self.assertIsNotNone(manifest.verification)
        assert manifest.verification is not None
        self.assertEqual(
            manifest.verification.candidates, {"F01": "pw_kvs/flash_memory.cc"}
        )
        self.assertEqual(manifest.verification.patch_file, "verifier.patch")

        # Repeated report during VERIFYING is idempotent.
        pending_again = run_dir.evaluate_report()
        self.assertEqual(
            pending_again.verdict, report.ReviewVerdict.PENDING_VERIFICATION
        )

        # Pass-1 responses are frozen once VERIFYING begins.
        saved_response = run_dir.response_path("pw-cpp-core").read_text(
            encoding="utf-8"
        )
        alt_evals = {
            "pw-cpp-core/no-dynamic-allocation": findings.RuleEvaluation(
                status=findings.RuleStatus.PASS,
                evidence="Attempted overwrite.",
            )
        }
        with self.assertRaises(errors.ReviewerError) as ctx:
            run_dir.record_response("pw-cpp-core", alt_evals)
        self.assertEqual(ctx.exception.code, "verification_already_started")
        self.assertEqual(
            run_dir.response_path("pw-cpp-core").read_text(encoding="utf-8"),
            saved_response,
        )

        # Recording verdicts advances to VERIFIED and supports retry.
        run_dir.record_verdicts(
            {
                "F01": verifier.VerifierVerdict(
                    verifier.VerifierDecision.CONFIRMED, "Confirmed first."
                )
            }
        )
        self.assertEqual(run_dir.load_manifest().phase, run.RunPhase.VERIFIED)
        with self.assertRaises(errors.ReviewerError) as ctx:
            run_dir.record_response("pw-cpp-core", alt_evals)
        self.assertEqual(ctx.exception.code, "verification_already_started")
        self.assertEqual(
            run_dir.response_path("pw-cpp-core").read_text(encoding="utf-8"),
            saved_response,
        )

        run_dir.record_verdicts(
            {
                "F01": verifier.VerifierVerdict(
                    verifier.VerifierDecision.REFUTED,
                    "SAFE_COUNTERFACTUAL: test helper only",
                )
            }
        )
        self.assertEqual(run_dir.load_manifest().phase, run.RunPhase.VERIFIED)

        # Final report applies latest verdicts and commits COMPLETE.
        final_report = run_dir.evaluate_report()
        self.assertEqual(final_report.verdict, report.ReviewVerdict.PASS)
        self.assertEqual(
            final_report.findings[0].disposition, findings.Disposition.REFUTED
        )
        self.assertEqual(run_dir.load_manifest().phase, run.RunPhase.COMPLETE)
        self.assertTrue(run_dir.report_json_path.is_file())
        self.assertTrue(run_dir.report_md_path.is_file())

        # Read-only reload in COMPLETE still reflects verifier verdicts.
        reloaded = run_dir.evaluate_report()
        self.assertEqual(reloaded, final_report)

    # pylint: enable=no-member

    def test_load_manifest_rejects_missing_or_corrupt_manifest(self) -> None:
        """Verifies missing, invalid JSON, and wrong schema_version errors."""
        run_dir = run.RunDir(self.tmp_dir / "empty")
        with self.assertRaises(errors.ReviewerError) as ctx:
            run_dir.load_manifest()
        self.assertEqual(ctx.exception.code, "manifest_not_found")

        run_dir.root.mkdir(parents=True)
        run_dir.manifest_path.write_text("{bad-json", encoding="utf-8")
        with self.assertRaises(errors.ReviewerError) as ctx:
            run_dir.load_manifest()
        self.assertEqual(ctx.exception.code, "invalid_manifest")

        run_dir.manifest_path.write_text(
            '{"schema_version": 99, "phase": "planned", "plan": {}}',
            encoding="utf-8",
        )
        with self.assertRaises(errors.ReviewerError) as ctx:
            run_dir.load_manifest()
        self.assertEqual(ctx.exception.code, "invalid_manifest")

    def test_manifest_from_dict_rejects_unknown_keys_and_unsafe_fields(
        self,
    ) -> None:
        """Verifies manifest rejects unknown keys, bad prompt_id, bad paths."""
        out_dir = self.tmp_dir / "validate"
        review_plan = plan.create_review_plan(
            suites=[self.suite],
            diff_text=_SAMPLE_DIFF,
            repo_root=self.tmp_dir,
            patch_path=out_dir / "target.patch",
        )
        base = run.RunManifest(
            phase=run.RunPhase.PLANNED, plan=review_plan
        ).to_dict()

        def mutate(fn):
            data = copy.deepcopy(base)
            fn(data)
            return data

        cases = {
            "bool_schema_version": mutate(
                lambda d: d.__setitem__("schema_version", True)
            ),
            "unknown_top_key": mutate(lambda d: d.__setitem__("extra", 1)),
            "unknown_plan_key": mutate(
                lambda d: d["plan"].__setitem__("extra", 1)
            ),
            "unknown_prompt_key": mutate(
                lambda d: d["plan"]["prompts"][0].__setitem__("extra", 1)
            ),
            "unknown_file_diff_key": mutate(
                lambda d: d["plan"]["files_by_path"][
                    "pw_kvs/flash_memory.cc"
                ].__setitem__("extra", 1)
            ),
            "unknown_rule_key": mutate(
                lambda d: d["plan"]["rules_by_id"][
                    "pw-cpp-core/no-dynamic-allocation"
                ].__setitem__("extra", 1)
            ),
            "traversal_prompt_id": mutate(
                lambda d: d["plan"]["prompts"][0].__setitem__(
                    "prompt_id", "../escape"
                )
            ),
            "unsafe_prompt_file_path": mutate(
                lambda d: d["plan"]["prompts"][0].__setitem__(
                    "file_paths", ["../escape.cc"]
                )
            ),
            "unsafe_file_diff_path": mutate(
                lambda d: d["plan"]["files_by_path"][
                    "pw_kvs/flash_memory.cc"
                ].__setitem__("path", "pw_kvs\\bad.cc")
            ),
            "unsafe_file_diff_old_path": mutate(
                lambda d: d["plan"]["files_by_path"][
                    "pw_kvs/flash_memory.cc"
                ].__setitem__("old_path", "/etc/passwd")
            ),
            "planned_with_report": mutate(
                lambda d: d.__setitem__(
                    "report",
                    {
                        "verdict": "PASS",
                        "json_file": "report.json",
                        "markdown_file": "report.md",
                    },
                )
            ),
            "complete_without_report": mutate(
                lambda d: d.__setitem__("phase", "complete")
            ),
            "unknown_report_key": mutate(
                lambda d: d.update(
                    {
                        "phase": "complete",
                        "report": {
                            "verdict": "PASS",
                            "json_file": "report.json",
                            "markdown_file": "report.md",
                            "extra": 1,
                        },
                    }
                )
            ),
            "planned_with_verification": mutate(
                lambda d: d.__setitem__(
                    "verification",
                    {
                        "prompt_file": "verifier.prompt.md",
                        "patch_file": None,
                        "response_file": None,
                        "candidates": {"F01": "pw_kvs/flash_memory.cc"},
                    },
                )
            ),
            "verifying_without_verification": mutate(
                lambda d: d.__setitem__("phase", "verifying")
            ),
            "verifying_with_response_file": mutate(
                lambda d: d.update(
                    {
                        "phase": "verifying",
                        "verification": {
                            "prompt_file": "verifier.prompt.md",
                            "patch_file": None,
                            "response_file": "verifier.response.json",
                            "candidates": {"F01": "pw_kvs/flash_memory.cc"},
                        },
                    }
                )
            ),
            "verified_without_response_file": mutate(
                lambda d: d.update(
                    {
                        "phase": "verified",
                        "verification": {
                            "prompt_file": "verifier.prompt.md",
                            "patch_file": None,
                            "response_file": None,
                            "candidates": {"F01": "pw_kvs/flash_memory.cc"},
                        },
                    }
                )
            ),
            "complete_with_pending_verification": mutate(
                lambda d: d.update(
                    {
                        "phase": "complete",
                        "verification": {
                            "prompt_file": "verifier.prompt.md",
                            "patch_file": None,
                            "response_file": None,
                            "candidates": {"F01": "pw_kvs/flash_memory.cc"},
                        },
                        "report": {
                            "verdict": "PASS",
                            "json_file": "report.json",
                            "markdown_file": "report.md",
                        },
                    }
                )
            ),
            "unknown_verification_key": mutate(
                lambda d: d.update(
                    {
                        "phase": "verifying",
                        "verification": {
                            "prompt_file": "verifier.prompt.md",
                            "patch_file": None,
                            "response_file": None,
                            "candidates": {"F01": "pw_kvs/flash_memory.cc"},
                            "extra": 1,
                        },
                    }
                )
            ),
            "unsafe_verification_candidate_path": mutate(
                lambda d: d.update(
                    {
                        "phase": "verifying",
                        "verification": {
                            "prompt_file": "verifier.prompt.md",
                            "patch_file": None,
                            "response_file": None,
                            "candidates": {"F01": "../escape.cc"},
                        },
                    }
                )
            ),
        }
        for name, payload in cases.items():
            with self.subTest(case=name):
                with self.assertRaises(errors.ReviewerError) as ctx:
                    run.RunManifest.from_dict(payload)
                self.assertEqual(ctx.exception.code, "invalid_manifest")

    def test_write_atomic_cleans_up_temp_file_on_failure(self) -> None:
        """Verifies write_atomic preserves target and cleans temp on error."""
        target = self.tmp_dir / "atomic" / "data.txt"
        run.write_atomic(target, "original\n")

        with mock.patch.object(
            run.os,
            "replace",
            autospec=True,
            side_effect=OSError("replace failed"),
        ):
            with self.assertRaisesRegex(OSError, "replace failed"):
                run.write_atomic(target, "corrupt\n")
        self.assertEqual(target.read_text(encoding="utf-8"), "original\n")
        self.assertEqual(list(target.parent.glob("*.tmp")), [])

        real_named_tmp = tempfile.NamedTemporaryFile

        class _FailingWriter:
            def __init__(self, name: str) -> None:
                self.name = name

            def write(self, _text: str) -> int:
                raise OSError(f"disk full: {self.name}")

        @contextlib.contextmanager
        def _failing_write_tmp(
            *args: Any, **kwargs: Any
        ) -> Iterator[_FailingWriter]:
            with real_named_tmp(*args, **kwargs) as handle:
                yield _FailingWriter(handle.name)

        with mock.patch.object(
            tempfile,
            "NamedTemporaryFile",
            autospec=True,
            side_effect=_failing_write_tmp,
        ):
            with self.assertRaisesRegex(OSError, "disk full"):
                run.write_atomic(target, "partial\n")
        self.assertEqual(target.read_text(encoding="utf-8"), "original\n")
        self.assertEqual(list(target.parent.glob("*.tmp")), [])

        run.write_atomic(target, "updated\n")
        self.assertEqual(target.read_text(encoding="utf-8"), "updated\n")

    def test_require_prompt_empty_plan_hint(self) -> None:
        """Verifies require_prompt gives a report hint when 0 prompts exist."""
        empty_plan = plan.create_review_plan(
            suites=[],
            diff_text=_SAMPLE_DIFF,
            commit_message="pw_kvs: Empty",
            repo_root=self.tmp_dir,
            base_ref="origin/main",
            patch_path=self.tmp_dir / "empty_out" / "target.patch",
        )
        manifest = run.RunManifest(phase=run.RunPhase.PLANNED, plan=empty_plan)
        with self.assertRaises(errors.ReviewerError) as ctx:
            manifest.require_prompt("pw-cpp-core")
        self.assertEqual(ctx.exception.code, "unknown_prompt_id")
        self.assertIn("report", ctx.exception.hint)
        self.assertNotIn("use one of:", ctx.exception.hint)

    def test_load_responses_rejects_unknown_rule_and_dir_corruption(
        self,
    ) -> None:
        """Verifies load_responses rejects unknown rule IDs and dir paths."""
        out_dir = self.tmp_dir / "corrupt_resp"
        review_plan = plan.create_review_plan(
            suites=[self.suite],
            diff_text=_SAMPLE_DIFF,
            repo_root=self.tmp_dir,
            patch_path=out_dir / "target.patch",
        )
        run_dir, _ = run.RunDir.create(out_dir, review_plan)
        resp_path = run_dir.response_path("pw-cpp-core")
        resp_path.write_text(
            '{"rules": {"pw-cpp-core/bogus": '
            '{"status": "PASS", "evidence": "ok", "findings": []}}}\n',
            encoding="utf-8",
        )
        with self.assertRaisesRegex(ValueError, "Unknown rule_id"):
            run_dir.load_responses(review_plan)

        resp_path.unlink()
        resp_path.mkdir()
        # POSIX raises IsADirectoryError; Windows raises PermissionError.
        with self.assertRaises((IsADirectoryError, PermissionError)):
            run_dir.load_responses(review_plan)


if __name__ == "__main__":
    unittest.main()
