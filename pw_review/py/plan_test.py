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
"""Unit tests for `pw_review.plan`."""

from __future__ import annotations

import os
from pathlib import Path
import tempfile
import textwrap
import unittest
from unittest import mock

from pw_review import diff, plan, suite

_CPP_SAMPLE_DIFF = textwrap.dedent(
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
    diff --git a/docs/README.md b/docs/README.md
    index 3333333..4444444 100644
    --- a/docs/README.md
    +++ b/docs/README.md
    @@ -1,1 +1,2 @@
     # Docs
    +Updated docs line.
    """
)


def _make_rule(
    rule_id: str,
    *,
    scope: tuple[str, ...] = ("**/*.cc", "**/*.h"),
    triggers: tuple[str, ...] = (),
    quote: str = "",
    section_overview: str = "",
) -> suite.Rule:
    return suite.Rule(
        id=rule_id,
        suite_id="pw-cpp-core",
        section_title="Memory & API",
        section_overview=section_overview,
        title=f"Title for {rule_id}",
        guidance=f"Guidance for {rule_id}.",
        scope=scope,
        triggers=triggers,
        quote=quote,
        suite_scope=("**/*.cc", "**/*.h"),
    )


def _make_cpp_suite(
    *rules: suite.Rule,
    overview: str = "",
    section_overview: str = "",
) -> suite.Suite:
    return suite.Suite(
        schema_version=1,
        suite_id="pw-cpp-core",
        title="Pigweed Embedded C++ Suite",
        overview=overview,
        scope=("**/*.cc", "**/*.h"),
        sections=(
            suite.Section(
                title="Memory & API",
                overview=section_overview,
                rules=rules,
            ),
        ),
    )


class PlanTest(unittest.TestCase):
    """Tests for path/trigger matching, prompt rendering, and discovery."""

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp_dir = Path(tmp.name)

    def test_build_prompt_for_suite_on_cpp_diff(self) -> None:
        """Verifies file path filtering and trigger pruning."""
        cpp_suite = _make_cpp_suite(
            _make_rule("no-dynamic-allocation", triggers=("std::vector",)),
            _make_rule("rule-of-five", triggers=("~", "operator=")),
            _make_rule("header-hygiene-and-cxx17", scope=("**/*.h",)),
            overview="Embedded C++ review rules.",
        )
        file_diffs = diff.parse_unified_diff(_CPP_SAMPLE_DIFF)
        self.assertEqual(len(file_diffs), 2)

        prompt = plan.build_prompt_for_suite(cpp_suite, file_diffs)
        self.assertIsNotNone(prompt)
        assert prompt is not None

        self.assertEqual(prompt.prompt_id, "pw-cpp-core")
        self.assertEqual(prompt.overview, "Embedded C++ review rules.")
        self.assertEqual(prompt.file_paths, ("pw_kvs/flash_memory.cc",))
        self.assertEqual(
            prompt.rule_ids, ("pw-cpp-core/no-dynamic-allocation",)
        )
        self.assertEqual(prompt.pruned_rule_ids, ("pw-cpp-core/rule-of-five",))
        self.assertNotIn(
            "pw-cpp-core/header-hygiene-and-cxx17",
            (*prompt.rule_ids, *prompt.pruned_rule_ids),
        )

    def test_build_prompt_for_suite_returns_none_when_unmatched_or_pruned(
        self,
    ) -> None:
        """Verifies None when no files match or all path-matched rules prune."""
        cpp_suite = _make_cpp_suite(
            _make_rule("no-dynamic-allocation", triggers=("std::vector",))
        )
        md_only_diff = diff.parse_unified_diff(
            "diff --git a/README.md b/README.md\n"
            "--- a/README.md\n"
            "+++ b/README.md\n"
            "@@ -1,1 +1,1 @@\n"
            "-old\n"
            "+new\n"
        )
        self.assertIsNone(plan.build_prompt_for_suite(cpp_suite, md_only_diff))

        untriggered_cpp = diff.parse_unified_diff(
            "diff --git a/pw_kvs/plain.cc b/pw_kvs/plain.cc\n"
            "--- a/pw_kvs/plain.cc\n"
            "+++ b/pw_kvs/plain.cc\n"
            "@@ -1,1 +1,2 @@\n"
            " int a = 1;\n"
            "+int b = 2;\n"
        )
        self.assertIsNone(
            plan.build_prompt_for_suite(cpp_suite, untriggered_cpp)
        )

    def test_build_prompts_for_suites_applies_scoped_overrides(self) -> None:
        """Verifies scoped rule overrides suppress base rules only per file."""
        cpp_suite = _make_cpp_suite(
            _make_rule("no-dynamic-allocation", triggers=("std::vector",))
        )
        overlay = suite.load_suite_from_text(
            "schema_version: 1\nsuite_id: pw-kvs-ov\ntitle: KVS\n"
            "scope: ['pw_kvs/**/*.cc']\nsections:\n  - title: M\n"
            "    rules:\n      - id: kvs-alloc\n        title: KVS alloc\n"
            "        overrides: ['pw-cpp-core/no-dynamic-allocation']\n"
            "        guidance: KVS-specific allocation rule for tests.\n"
        )
        multi_diffs = diff.parse_unified_diff(
            _CPP_SAMPLE_DIFF + "\ndiff --git a/pw_rpc/ch.cc b/pw_rpc/ch.cc\n"
            "--- a/pw_rpc/ch.cc\n+++ b/pw_rpc/ch.cc\n"
            "@@ -1,1 +1,2 @@\n int x;\n+std::vector<int> v;\n"
        )
        prompts = plan.build_prompts_for_suites(
            [cpp_suite, overlay], multi_diffs
        )
        self.assertEqual(len(prompts), 2)
        self.assertEqual(prompts[0].prompt_id, "pw-cpp-core")
        self.assertEqual(prompts[0].file_paths, ("pw_rpc/ch.cc",))
        self.assertEqual(prompts[1].prompt_id, "pw-kvs-ov")
        self.assertEqual(prompts[1].file_paths, ("pw_kvs/flash_memory.cc",))

    def test_render_prompt_markdown_inline_and_pointer_modes(self) -> None:
        """Verifies inlined diff vs. line-limit and UTF-8 byte overflow."""
        section_overview = "Memory and special member rules."
        cpp_suite = _make_cpp_suite(
            _make_rule(
                "no-dynamic-allocation",
                triggers=("std::vector",),
                quote="Never allocate on heap.",
                section_overview=section_overview,
            ),
            _make_rule(
                "rule-of-five",
                triggers=("~", "operator="),
                section_overview=section_overview,
            ),
            overview="Embedded C++ review rules.",
            section_overview=section_overview,
        )
        patch_path = self.tmp_dir / "pw-cpp-core.patch"
        review_plan = plan.create_review_plan(
            suites=[cpp_suite],
            diff_text=_CPP_SAMPLE_DIFF,
            commit_message="pw_kvs: Add scratch vector",
            repo_root=self.tmp_dir,
            patch_path=self.tmp_dir / "target.patch",
        )
        self.assertEqual(len(review_plan.prompts), 1)
        prompt = review_plan.prompts[0]

        inlined = plan.render_prompt_markdown(
            prompt,
            rules_by_id=review_plan.rules_by_id,
            files_by_path=review_plan.files_by_path,
            commit_message="pw_kvs: Add scratch vector",
            repo_root=self.tmp_dir,
            patch_path=patch_path,
        )
        self.assertFalse(inlined.uses_patch_file)
        self.assertNotIn("- **Patch Path:**", inlined.markdown)
        self.assertIn(
            "- **Other Changed Files in CL (out of scope here):** "
            "`docs/README.md`",
            inlined.markdown,
        )
        self.assertIn("Embedded C++ review rules.", inlined.markdown)
        self.assertIn("## Change Description", inlined.markdown)
        self.assertIn("pw_kvs: Add scratch vector", inlined.markdown)
        self.assertIn("## Assigned Review Rules", inlined.markdown)
        self.assertIn("### Memory & API", inlined.markdown)
        self.assertIn("Memory and special member rules.", inlined.markdown)
        self.assertIn("[pw-cpp-core/no-dynamic-allocation]", inlined.markdown)
        self.assertNotIn("Never allocate on heap.", inlined.markdown)
        self.assertIn("```diff", inlined.markdown)
        self.assertIn("  11 +  std::vector<int> scratch;", inlined.markdown)
        self.assertIn("## Pruned Rules", inlined.markdown)
        self.assertIn(
            "Omit pruned rules unless reporting a finding.",
            inlined.markdown,
        )
        self.assertIn("`pw-cpp-core/rule-of-five`", inlined.markdown)
        self.assertIn("## Output Format", inlined.markdown)
        self.assertIn("respond --out-dir", inlined.markdown)
        self.assertIn("--prompt-id pw-cpp-core", inlined.markdown)
        self.assertIn("--input -", inlined.markdown)

        with mock.patch.object(plan, "DEFAULT_MAX_PROMPT_LINES", 10):
            pointer = plan.render_prompt_markdown(
                prompt,
                rules_by_id=review_plan.rules_by_id,
                files_by_path=review_plan.files_by_path,
                commit_message="",
                repo_root=self.tmp_dir,
                patch_path=patch_path,
            )
        self.assertTrue(pointer.uses_patch_file)
        self.assertIn(f"- **Patch Path:** `{patch_path}`", pointer.markdown)
        self.assertIn("changed lines, not inlined", pointer.markdown)
        self.assertIn(
            f"Read the diff for these files from `{patch_path}` (9 lines):",
            pointer.markdown,
        )
        self.assertIn("`pw_kvs/flash_memory.cc` (`+1 / -0`)", pointer.markdown)
        self.assertNotIn("```diff", pointer.markdown)

        # Multi-byte UTF-8 lines under 800 lines still overflow the byte cap.
        wide_line = "é" * 3000
        wide_diff = (
            "diff --git a/pw_kvs/wide.cc b/pw_kvs/wide.cc\n"
            "--- a/pw_kvs/wide.cc\n+++ b/pw_kvs/wide.cc\n"
            "@@ -1,1 +1,11 @@\n"
            " // header\n"
            + "\n".join(f"+  // std::vector {wide_line}" for _ in range(10))
            + "\n"
        )
        wide_plan = plan.create_review_plan(
            suites=[cpp_suite],
            diff_text=wide_diff,
            repo_root=self.tmp_dir,
            patch_path=self.tmp_dir / "target.patch",
        )
        wide_rendered = plan.render_prompt_markdown(
            wide_plan.prompts[0],
            rules_by_id=wide_plan.rules_by_id,
            files_by_path=wide_plan.files_by_path,
            repo_root=self.tmp_dir,
            patch_path=patch_path,
        )
        self.assertTrue(wide_rendered.uses_patch_file)

        empty_files = plan.render_diff_section(
            base_header=["# Header"],
            body_prefix=["Body"],
            tail=["Tail"],
            files=(),
            patch_path=patch_path,
        )
        self.assertFalse(empty_files.uses_patch_file)
        self.assertEqual(empty_files.markdown, "# Header\n\nBody\nTail")
        self.assertNotIn("Target Files:", empty_files.markdown)
        self.assertNotIn("Target Diff", empty_files.markdown)

    def test_large_diff_over_1600_lines_renders_all_800_line_chunks(
        self,
    ) -> None:
        """Verifies diffs over 1,600 lines emit all 800-line chunks."""
        cpp_suite = _make_cpp_suite(
            _make_rule("no-dynamic-allocation", triggers=("std::vector",))
        )
        added_body = "\n".join(
            f"+  std::vector<int> v{i};" for i in range(1700)
        )
        large_diff = (
            "diff --git a/pw_kvs/flash_memory.cc b/pw_kvs/flash_memory.cc\n"
            "index 1111111..2222222 100644\n"
            "--- a/pw_kvs/flash_memory.cc\n"
            "+++ b/pw_kvs/flash_memory.cc\n"
            "@@ -1,1 +1,1701 @@\n"
            " // header\n"
            f"{added_body}\n"
        )
        review_plan = plan.create_review_plan(
            suites=[cpp_suite],
            diff_text=large_diff,
            repo_root=self.tmp_dir,
            patch_path=self.tmp_dir / "target.patch",
        )
        prompt = review_plan.prompts[0]
        patch_path = self.tmp_dir / "pw-cpp-core.patch"
        rendered = plan.render_prompt_markdown(
            prompt,
            rules_by_id=review_plan.rules_by_id,
            files_by_path=review_plan.files_by_path,
            repo_root=self.tmp_dir,
            patch_path=patch_path,
        )
        self.assertTrue(rendered.uses_patch_file)
        self.assertIn(
            "- **Other Changed Files in CL:** none", rendered.markdown
        )
        self.assertIn("1-800, 801-1600, 1601-1706", rendered.markdown)

    def test_discover_suite_paths(self) -> None:
        """Verifies global suite discovery and matching on renames/deletes."""
        global_suite = self.tmp_dir / "pw_review/suites/pw_cpp_core.yaml"
        global_suite.parent.mkdir(parents=True, exist_ok=True)
        global_suite.write_text(
            textwrap.dedent(
                """\
                schema_version: 1
                suite_id: pw-cpp-core
                title: C++ Core Suite
                scope:
                  - '**/*.cc'
                sections:
                  - title: Checks
                    rules:
                      - id: check-item
                        title: Verify C++ invariant
                        guidance: Confirm invariant holds in matched files.
                """
            ),
            encoding="utf-8",
        )
        # Local REVIEW.yaml files are ignored by global-only discovery.
        (self.tmp_dir / "REVIEW.yaml").write_text(
            "schema_version: 1\n", encoding="utf-8"
        )

        combined_diff = _CPP_SAMPLE_DIFF + textwrap.dedent(
            """\
            diff --git a/pw_old/moved.cc b/pw_new/moved.txt
            similarity index 100%
            rename from pw_old/moved.cc
            rename to pw_new/moved.txt
            diff --git a/pw_del/gone.cc b/pw_del/gone.cc
            deleted file mode 100644
            --- a/pw_del/gone.cc
            +++ /dev/null
            @@ -1,1 +0,0 @@
            -int gone = 1;
            """
        )
        discovered = plan.discover_suite_paths(self.tmp_dir)
        self.assertEqual(discovered, [global_suite.resolve()])

        suites = suite.load_suite_catalog(discovered)
        review_plan = plan.create_review_plan(
            suites=suites,
            diff_text=combined_diff,
            repo_root=self.tmp_dir,
            patch_path=self.tmp_dir / "target.patch",
        )
        self.assertEqual(
            [p.prompt_id for p in review_plan.prompts], ["pw-cpp-core"]
        )
        self.assertEqual(
            review_plan.prompts[0].file_paths,
            ("pw_kvs/flash_memory.cc", "pw_new/moved.txt", "pw_del/gone.cc"),
        )

    def test_prompt_hardening_fences_boundary_escaping_and_quoting(
        self,
    ) -> None:
        """Verifies dynamic fences, boundary notice, table escaping, quoting."""
        cpp_suite = _make_cpp_suite(
            _make_rule("no-dynamic-allocation", triggers=("std::vector",)),
            suite.Rule(
                id="pipe-rule",
                suite_id="pw-cpp-core",
                section_title="Memory & API",
                title="Avoid a | b\nacross lines",
                guidance="Keep rule titles safe in tables.",
                scope=("**/*.cc",),
                triggers=("foo|bar",),
                suite_scope=("**/*.cc",),
            ),
        )
        fenced_diff = (
            "diff --git a/pw_kvs/doc.cc b/pw_kvs/doc.cc\n"
            "--- a/pw_kvs/doc.cc\n+++ b/pw_kvs/doc.cc\n"
            "@@ -1,1 +1,2 @@\n // header\n"
            "+// ```std::vector```\n"
        )
        out_dir = self.tmp_dir / "run with space"
        review_plan = plan.create_review_plan(
            suites=[cpp_suite],
            diff_text=fenced_diff,
            commit_message="Subject\n````\nbody\n````",
            repo_root=self.tmp_dir,
            patch_path=out_dir / "target.patch",
        )
        with mock.patch.dict(
            os.environ, {"_PW_REVIEW_INVOCATION": "custom-review-cli"}
        ):
            rendered = plan.render_prompt_markdown(
                review_plan.prompts[0],
                rules_by_id=review_plan.rules_by_id,
                files_by_path=review_plan.files_by_path,
                commit_message=review_plan.commit_message,
                repo_root=self.tmp_dir,
                patch_path=out_dir / "pw-cpp-core.patch",
            )
        self.assertIn(f"> {plan.DATA_BOUNDARY_NOTICE}", rendered.markdown)
        self.assertLess(
            rendered.markdown.index(plan.DATA_BOUNDARY_NOTICE),
            rendered.markdown.index("## Change Description"),
        )
        self.assertIn(
            "`````text\nSubject\n````\nbody\n````\n`````", rendered.markdown
        )
        self.assertIn("````diff\n", rendered.markdown)
        self.assertIn(
            r"| `pw-cpp-core/pipe-rule` | `should-fix` | "
            r"Avoid a \| b across lines | `foo\|bar` |",
            rendered.markdown,
        )
        self.assertIn(
            f"custom-review-cli respond --out-dir '{out_dir}' "
            "--prompt-id pw-cpp-core",
            rendered.markdown,
        )

    def test_discover_suite_paths_rejects_escaping_and_broken_symlinks(
        self,
    ) -> None:
        """Verifies escaping or broken suite symlinks fail loudly."""
        outside_tmp = tempfile.TemporaryDirectory()
        self.addCleanup(outside_tmp.cleanup)
        outside = Path(outside_tmp.name) / "evil.yaml"
        outside.write_text("schema_version: 1\n", encoding="utf-8")

        repo = self.tmp_dir / "repo"
        global_dir = repo / "pw_review/suites"
        global_dir.mkdir(parents=True)
        good = global_dir / "good.yaml"
        good.write_text("schema_version: 1\n", encoding="utf-8")
        self.assertEqual(plan.discover_suite_paths(repo), [good.resolve()])

        escape = global_dir / "escape.yaml"
        escape.symlink_to(outside)
        with self.assertRaisesRegex(ValueError, "escapes repository root"):
            plan.discover_suite_paths(repo)
        escape.unlink()

        broken = global_dir / "broken.yaml"
        broken.symlink_to(global_dir / "missing.yaml")
        with self.assertRaisesRegex(ValueError, "Cannot resolve suite path"):
            plan.discover_suite_paths(repo)
        broken.unlink()

        subdir = global_dir / "dir.yaml"
        subdir.mkdir()
        with self.assertRaisesRegex(ValueError, "not a regular file"):
            plan.discover_suite_paths(repo)

    def test_create_review_plan_rejects_duplicate_file_paths(self) -> None:
        """Verifies duplicate diff entries for one path raise ValueError."""
        cpp_suite = _make_cpp_suite(
            _make_rule("no-dynamic-allocation", triggers=("std::vector",))
        )
        dup_diff = _CPP_SAMPLE_DIFF + _CPP_SAMPLE_DIFF
        with self.assertRaisesRegex(ValueError, "Duplicate diff entry"):
            plan.create_review_plan(
                suites=[cpp_suite],
                diff_text=dup_diff,
                repo_root=self.tmp_dir,
                patch_path=self.tmp_dir / "target.patch",
            )

    def test_discover_local_suite_paths(self) -> None:
        """Verifies local REVIEW.yaml discovery across modified/renamed/del."""

        def write_mini_suite(path: Path, suite_id: str, scope: str) -> None:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(
                textwrap.dedent(
                    f"""\
                    schema_version: 1
                    suite_id: {suite_id}
                    title: {suite_id} Suite
                    scope:
                      - '{scope}'
                    sections:
                      - title: Checks
                        rules:
                          - id: check-item
                            title: Verify invariant for {suite_id}
                            guidance: Confirm invariant holds in matched files.
                    """
                ),
                encoding="utf-8",
            )

        global_suite = self.tmp_dir / "pw_review/suites/pw_cpp_core.yaml"
        root_review = self.tmp_dir / "REVIEW.yaml"
        kvs_review = self.tmp_dir / "pw_kvs/REVIEW.yaml"
        old_review = self.tmp_dir / "pw_old/REVIEW.yaml"
        new_review = self.tmp_dir / "pw_new/REVIEW.yaml"
        del_review = self.tmp_dir / "pw_del/REVIEW.yaml"
        write_mini_suite(global_suite, "pw-cpp-core", "**/*.cc")
        write_mini_suite(root_review, "root-review", "**/*")
        write_mini_suite(kvs_review, "pw-kvs-review", "**/*.cc")
        write_mini_suite(old_review, "pw-old-review", "**/*.cc")
        write_mini_suite(new_review, "pw-new-review", "**/*.cc")
        write_mini_suite(del_review, "pw-del-review", "**/*.cc")

        combined_diff = _CPP_SAMPLE_DIFF + textwrap.dedent(
            """\
            diff --git a/pw_old/moved.cc b/pw_new/moved.cc
            similarity index 100%
            rename from pw_old/moved.cc
            rename to pw_new/moved.cc
            diff --git a/pw_del/gone.cc b/pw_del/gone.cc
            deleted file mode 100644
            --- a/pw_del/gone.cc
            +++ /dev/null
            @@ -1,1 +0,0 @@
            -int gone = 1;
            """
        )
        file_diffs = diff.parse_unified_diff(combined_diff)
        discovered = plan.discover_suite_paths(self.tmp_dir, file_diffs)
        self.assertEqual(
            discovered,
            [
                global_suite.resolve(),
                root_review.resolve(),
                del_review.resolve(),
                kvs_review.resolve(),
                new_review.resolve(),
                old_review.resolve(),
            ],
        )

        suites = suite.load_suite_catalog(discovered, repo_root=self.tmp_dir)
        review_plan = plan.create_review_plan(
            suites=suites,
            diff_text="ignored when file_diffs passed",
            file_diffs=file_diffs,
            repo_root=self.tmp_dir,
            patch_path=self.tmp_dir / "target.patch",
        )
        self.assertEqual(
            [p.prompt_id for p in review_plan.prompts],
            [
                "pw-cpp-core",
                "pw-del-review",
                "pw-kvs-review",
                "pw-new-review",
                "pw-old-review",
                "root-review",
            ],
        )

        # Escaping local REVIEW.yaml / RISK.yaml symlinks fail closed.
        outside_tmp = tempfile.TemporaryDirectory()
        self.addCleanup(outside_tmp.cleanup)
        outside = Path(outside_tmp.name) / "evil.yaml"
        outside.write_text("schema_version: 1\n", encoding="utf-8")
        esc_repo = self.tmp_dir / "esc_repo"
        (esc_repo / "pw_kvs").mkdir(parents=True)
        (esc_repo / "pw_kvs/REVIEW.yaml").symlink_to(outside)
        with self.assertRaisesRegex(ValueError, "escapes repository root"):
            plan.discover_suite_paths(esc_repo, file_diffs)
        (esc_repo / "pw_kvs/REVIEW.yaml").unlink()
        (esc_repo / "pw_kvs/RISK.yaml").symlink_to(outside)
        with self.assertRaisesRegex(ValueError, "escapes repository root"):
            plan.discover_suite_paths(esc_repo, file_diffs)

    def test_discover_suite_paths_includes_risk_yaml(self) -> None:
        """Verifies root and module `RISK.yaml` discovery and plan policies."""

        def write_risk_suite(path: Path, suite_id: str, min_risk: str) -> None:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(
                textwrap.dedent(
                    f"""\
                    schema_version: 1
                    suite_id: {suite_id}
                    title: {suite_id} Risk
                    scope: ['**/*.cc']
                    risk:
                      min_risk: {min_risk}
                      owners: ['{suite_id}-owners@']
                    sections:
                      - title: Risk Checks
                        risk_class: data
                        rules:
                          - id: invariant-check
                            title: Preserve risk invariant for {suite_id}
                            guidance: Confirm invariant holds in matched files.
                    """
                ),
                encoding="utf-8",
            )

        root_risk = self.tmp_dir / "RISK.yaml"
        kvs_risk = self.tmp_dir / "pw_kvs/RISK.yaml"
        del_risk = self.tmp_dir / "pw_del/RISK.yaml"
        write_risk_suite(root_risk, "root-risk", "low")
        write_risk_suite(kvs_risk, "pw-kvs-risk", "medium")
        write_risk_suite(del_risk, "pw-del-risk", "high")

        combined_diff = _CPP_SAMPLE_DIFF + textwrap.dedent(
            """\
            diff --git a/pw_del/gone.cc b/pw_del/gone.cc
            deleted file mode 100644
            --- a/pw_del/gone.cc
            +++ /dev/null
            @@ -1,1 +0,0 @@
            -int gone = 1;
            """
        )
        file_diffs = diff.parse_unified_diff(combined_diff)
        discovered = plan.discover_suite_paths(self.tmp_dir, file_diffs)
        self.assertEqual(
            discovered,
            [
                root_risk.resolve(),
                del_risk.resolve(),
                kvs_risk.resolve(),
            ],
        )

        suites = suite.load_suite_catalog(discovered, repo_root=self.tmp_dir)
        review_plan = plan.create_review_plan(
            suites=suites,
            diff_text=combined_diff,
            repo_root=self.tmp_dir,
            patch_path=self.tmp_dir / "target.patch",
        )
        self.assertEqual(
            sorted(review_plan.risk_policies),
            ["pw-del-risk", "pw-kvs-risk", "root-risk"],
        )
        self.assertEqual(
            review_plan.risk_policies["pw-kvs-risk"].min_risk,
            suite.RiskLevel.MEDIUM,
        )


if __name__ == "__main__":
    unittest.main()
