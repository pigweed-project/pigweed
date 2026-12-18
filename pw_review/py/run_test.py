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

import contextlib
import copy
from pathlib import Path
import tempfile
import textwrap
import unittest
from unittest import mock

from pw_review import errors, plan, run, suite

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
                """
            )
        )

    def test_create_roundtrip_and_refuses_existing_manifest(self) -> None:
        """Verifies RunDir.create writes artifacts and refuses reuse."""
        out_dir = self.tmp_dir / "run_out"
        review_plan = plan.create_review_plan(
            suites=[self.suite],
            diff_text=_SAMPLE_DIFF,
            commit_message="pw_kvs: Add scratch vector",
            repo_root=self.tmp_dir,
            base_ref="origin/main",
            patch_path=out_dir / "target.patch",
        )
        with mock.patch.object(plan, "DEFAULT_MAX_PROMPT_LINES", 10):
            run_dir, manifest = run.RunDir.create(
                out_dir, review_plan, diff_text=_SAMPLE_DIFF
            )

        self.assertEqual(manifest.phase, run.RunPhase.PLANNED)
        self.assertTrue(run_dir.target_patch_path.is_file())
        self.assertTrue(run_dir.prompt_path("pw-cpp-core").is_file())
        self.assertTrue(run_dir.prompt_patch_path("pw-cpp-core").is_file())
        self.assertTrue(run_dir.manifest_path.is_file())

        reloaded = run_dir.load_manifest()
        self.assertEqual(reloaded, manifest)
        self.assertEqual(reloaded.plan, review_plan)

        with self.assertRaises(errors.ReviewerError) as ctx:
            run.RunDir.create(out_dir, review_plan, diff_text=_SAMPLE_DIFF)
        self.assertEqual(ctx.exception.code, "manifest_already_exists")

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

        with mock.patch("os.replace", side_effect=OSError("replace failed")):
            with self.assertRaises(OSError):
                run.write_atomic(target, "corrupt\n")
        self.assertEqual(target.read_text(encoding="utf-8"), "original\n")
        self.assertEqual(list(target.parent.glob("*.tmp")), [])

        real_named_tmp = tempfile.NamedTemporaryFile

        @contextlib.contextmanager
        def _failing_write_tmp(*args, **kwargs):
            with real_named_tmp(*args, **kwargs) as handle:
                fake = mock.MagicMock(wraps=handle)
                fake.name = handle.name
                fake.write.side_effect = OSError("disk full")
                yield fake

        with mock.patch.object(
            tempfile, "NamedTemporaryFile", side_effect=_failing_write_tmp
        ):
            with self.assertRaises(OSError):
                run.write_atomic(target, "partial\n")
        self.assertEqual(target.read_text(encoding="utf-8"), "original\n")
        self.assertEqual(list(target.parent.glob("*.tmp")), [])

        run.write_atomic(target, "updated\n")
        self.assertEqual(target.read_text(encoding="utf-8"), "updated\n")


if __name__ == "__main__":
    unittest.main()
