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
"""Unit tests for `pw_review.suite`."""

from __future__ import annotations

from dataclasses import asdict
import json
from pathlib import Path
import tempfile
import textwrap
import unittest

from jsonschema import Draft202012Validator  # type: ignore[import-untyped]

from pw_review import suite, validation

_TEST_VALIDATOR = Draft202012Validator(
    {
        "type": "object",
        "required": ["schema_version", "suite_id"],
        "properties": {
            "schema_version": {"type": "integer", "const": 1},
            "suite_id": {"type": "string", "pattern": r"^[a-z0-9-]+$"},
        },
    }
)


def _suite_yaml(
    suite_id: str, rules_yaml: str, *, scope: str = "'**/*.cc'"
) -> str:
    indented_rules = textwrap.indent(
        textwrap.dedent(rules_yaml).strip(), "      "
    )
    return (
        f"schema_version: 1\n"
        f"suite_id: {suite_id}\n"
        f"title: Suite {suite_id}\n"
        f"scope:\n"
        f"  - {scope}\n"
        f"sections:\n"
        f"  - title: Section\n"
        f"    rules:\n"
        f"{indented_rules}\n"
    )


class SuiteTest(unittest.TestCase):
    """Tests for 3-level YAML suite parsing, inheritance, and catalogs."""

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp_dir = Path(tmp.name)

    def _write_yaml(self, filename: str, content: str) -> Path:
        path = self.tmp_dir / filename
        path.parent.mkdir(parents=True, exist_ok=True)
        cleaned = textwrap.dedent(content).strip() + "\n"
        path.write_text(cleaned, encoding="utf-8")
        return path

    def test_severity_rank(self) -> None:
        """Verifies numeric `Severity.rank` ordering."""
        self.assertEqual(suite.Severity.NIT.rank, 1)
        self.assertEqual(suite.Severity.SHOULD_FIX.rank, 2)
        self.assertEqual(suite.Severity.BLOCKING.rank, 3)

    def test_load_yaml_from_text_and_file(self) -> None:
        """Verifies YAML text and file loading with JSON schema validation."""
        body = _suite_yaml(
            "demo-suite",
            """
            - id: sample-rule
              title: Sample rule title
              guidance: Verify that sample rule guidance is followed.
            """,
        )
        parsed = validation.load_yaml_text(body, _TEST_VALIDATOR)
        self.assertEqual(parsed["suite_id"], "demo-suite")

        from_text_suite = suite.load_suite_from_text(body)
        self.assertEqual(from_text_suite.suite_id, "demo-suite")

        path = self._write_yaml("demo.yaml", body)
        from_file_suite = suite.load_suite(path)
        self.assertEqual(from_file_suite.suite_id, "demo-suite")

    def test_load_yaml_rejects_schema_violation(self) -> None:
        """Verifies `load_yaml_text` rejects invalid schema fields."""
        with self.assertRaisesRegex(ValueError, "Schema validation failed"):
            validation.load_yaml_text(
                "schema_version: 1\nsuite_id: INVALID_SLUG\n",
                _TEST_VALIDATOR,
            )

    def test_load_yaml_rejects_invalid_yaml_syntax(self) -> None:
        """Verifies `load_yaml_text` rejects malformed YAML syntax."""
        with self.assertRaisesRegex(ValueError, "Invalid YAML syntax"):
            validation.load_yaml_text("suite_id: [unclosed\n", _TEST_VALIDATOR)

    def test_load_json_from_text_valid_and_errors(self) -> None:
        """Verifies `load_json_text` parses JSON and validates schemas."""
        parsed = validation.load_yaml_text(
            _suite_yaml(
                "json-suite",
                """
                - id: json-rule
                  title: Sample JSON rule
                  guidance: Verify that JSON rule validation works properly.
                """,
            ),
            _TEST_VALIDATOR,
        )
        reloaded = validation.load_json_text(
            json.dumps(parsed), _TEST_VALIDATOR
        )
        self.assertEqual(reloaded["suite_id"], "json-suite")
        with self.assertRaisesRegex(ValueError, "Invalid JSON syntax"):
            validation.load_json_text("{not-json", _TEST_VALIDATOR)
        with self.assertRaisesRegex(ValueError, "Schema validation failed at"):
            validation.load_json_text('{"schema_version": 2}', _TEST_VALIDATOR)

    def test_three_level_inheritance_and_scope_narrowing(self) -> None:
        """Verifies Suite -> Section -> Rule inheritance and scope narrowing."""
        suite_path = self._write_yaml(
            "inherit.yaml",
            """
            schema_version: 1
            suite_id: pw-inherit
            title: Inheritance Test Suite
            overview: Suite-level overview text.
            severity: blocking
            category: bug
            subtractive: true
            doc: https://pigweed.dev/style/cpp.html
            scope:
              - 'pw_foo/**'
            exclude:
              - '**/*_fuzztest.cc'
            sections:
              - title: Suite Defaults Section
                rules:
                  - id: direct-rule
                    title: Inherits non-default suite attributes directly
                    guidance: Check that non-default suite attributes propagate.
              - title: Memory Discipline
                overview: Section-level overview text.
                severity: should-fix
                category: size
                subtractive: false
                doc: https://pigweed.dev/code_reviews.html
                scope:
                  - '**/*.cc'
                  - '**/*.h'
                exclude:
                  - '**/*_test.cc'
                rules:
                  - id: inherited-rule
                    title: Inherits all section defaults
                    guidance: Check that all section defaults propagate cleanly.
                  - id: overridden-rule
                    title: Overrides section attributes at rule level
                    severity: nit
                    category: api
                    subtractive: true
                    doc: https://pigweed.dev/style/doxygen.html
                    quote: Write the comment for the caller in public headers.
                    scope:
                      - '**/*.h'
                    exclude:
                      - '**/internal/**'
                    guidance: Check that rule-level attributes override section.
            """,
        )
        loaded_suite = suite.load_suite(suite_path)
        self.assertEqual(loaded_suite.schema_version, 1)
        self.assertEqual(loaded_suite.suite_id, "pw-inherit")
        self.assertEqual(len(loaded_suite.rules), 3)

        r_dir, r_inh, r_ovr = loaded_suite.rules
        self.assertEqual(r_dir.id, "direct-rule")
        self.assertEqual(r_dir.suite_id, "pw-inherit")
        self.assertEqual(r_dir.rule_id, "pw-inherit/direct-rule")
        self.assertEqual(r_dir.section_title, "Suite Defaults Section")
        self.assertEqual(r_dir.section_overview, "")
        self.assertEqual(r_dir.severity, suite.Severity.BLOCKING)
        self.assertEqual(r_dir.category, suite.Category.BUG)
        self.assertTrue(r_dir.subtractive)
        self.assertEqual(r_dir.doc, "https://pigweed.dev/style/cpp.html")
        self.assertEqual(r_dir.scope, ("pw_foo/**",))
        self.assertEqual(r_dir.suite_scope, ("pw_foo/**",))
        self.assertEqual(r_dir.exclude, ("**/*_fuzztest.cc",))

        self.assertEqual(r_inh.id, "inherited-rule")
        self.assertEqual(r_inh.suite_id, "pw-inherit")
        self.assertEqual(r_inh.rule_id, "pw-inherit/inherited-rule")
        self.assertEqual(r_inh.section_overview, "Section-level overview text.")
        self.assertEqual(r_inh.severity, suite.Severity.SHOULD_FIX)
        self.assertEqual(r_inh.category, suite.Category.SIZE)
        self.assertFalse(r_inh.subtractive)
        self.assertEqual(r_inh.doc, "https://pigweed.dev/code_reviews.html")
        self.assertEqual(r_inh.scope, ("**/*.cc", "**/*.h"))
        self.assertEqual(r_inh.suite_scope, ("pw_foo/**",))
        self.assertEqual(r_inh.exclude, ("**/*_fuzztest.cc", "**/*_test.cc"))

        self.assertTrue(r_inh.matches_path("pw_foo/bar.cc"))
        self.assertFalse(r_inh.matches_path("pw_bar/bar.cc"))
        self.assertFalse(r_inh.matches_path("pw_foo/bar_test.cc"))
        self.assertFalse(r_inh.matches_path("pw_foo/bar_fuzztest.cc"))

        self.assertEqual(r_ovr.severity, suite.Severity.NIT)
        self.assertEqual(r_ovr.category, suite.Category.API)
        self.assertTrue(r_ovr.subtractive)
        self.assertEqual(r_ovr.doc, "https://pigweed.dev/style/doxygen.html")
        self.assertEqual(
            r_ovr.exclude,
            ("**/*_fuzztest.cc", "**/*_test.cc", "**/internal/**"),
        )
        self.assertTrue(r_ovr.matches_path("pw_foo/public/foo.h"))
        self.assertFalse(r_ovr.matches_path("pw_foo/foo.cc"))
        self.assertFalse(r_ovr.matches_path("pw_foo/internal/foo.h"))

    def test_triggers_matching_and_serialization_roundtrip(self) -> None:
        """Verifies trigger regex matching and Rule dict round-tripping."""
        rule = suite.Rule(
            id="no-dynamic-allocation",
            suite_id="pw-cpp-core",
            section_title="Embedded Memory",
            section_overview="Zero heap allocation in core C++ modules.",
            title="Disallow heap allocation",
            guidance="Use fixed-capacity containers or explicit Allocator.",
            severity=suite.Severity.BLOCKING,
            category=suite.Category.SIZE,
            subtractive=True,
            doc="https://pigweed.dev/style/cpp.html",
            quote="Never automatically allocate heap memory.",
            scope=("**/*.cc",),
            exclude=("**/*_test.cc",),
            triggers=("std::vector", r"\bmalloc\b", "~", "operator="),
            overrides=("pw-base/old-alloc",),
            suite_scope=("**/*.cc", "**/*.h"),
        )
        self.assertEqual(rule.suite_id, "pw-cpp-core")
        self.assertEqual(rule.rule_id, "pw-cpp-core/no-dynamic-allocation")
        self.assertTrue(rule.matches_changed_text("std::vector<int> items;"))
        self.assertTrue(rule.matches_changed_text("void* p = malloc(16);"))
        self.assertTrue(rule.matches_changed_text("~MyClass() {}"))
        self.assertTrue(
            rule.matches_changed_text("MyClass& operator=(const MyClass&);")
        )
        self.assertFalse(rule.matches_changed_text("int my_malloc_count = 0;"))

        serialized = json.loads(json.dumps(asdict(rule)))
        restored = suite.Rule.from_dict(serialized)
        self.assertEqual(restored, rule)

        default_rule = suite.Rule("minimal", "pw-demo")
        self.assertEqual(default_rule.rule_id, "pw-demo/minimal")
        self.assertTrue(default_rule.matches_path("README.md"))
        self.assertEqual(
            suite.Rule.from_dict(asdict(default_rule)), default_rule
        )

        untriggered = suite.Rule.from_dict({**serialized, "triggers": []})
        self.assertTrue(untriggered.matches_changed_text("any changed text"))

    def test_compile_trigger_pattern_rejects_empty_triggers(self) -> None:
        """Verifies `compile_trigger_pattern` rejects an empty trigger tuple."""
        with self.assertRaisesRegex(ValueError, "must not be empty"):
            suite.compile_trigger_pattern(())

    def test_compile_trigger_pattern_rejects_invalid_regex(self) -> None:
        """Verifies `compile_trigger_pattern` rejects malformed regexes."""
        with self.assertRaisesRegex(ValueError, "Invalid trigger regex"):
            suite.compile_trigger_pattern(("[unclosed",))

    def test_load_suite_rejects_self_override(self) -> None:
        """Verifies a rule cannot list its own `rule_id` in `overrides`."""
        self_override_yaml = _suite_yaml(
            "pw-self",
            """
            - id: loop-rule
              title: Rule overriding itself
              overrides:
                - pw-self/loop-rule
              guidance: Verify self-override raises ValueError at load time.
            """,
        )
        with self.assertRaisesRegex(ValueError, "cannot override itself"):
            suite.load_suite_from_text(self_override_yaml)

    def test_load_suite_rejects_duplicate_rule_id(self) -> None:
        """Verifies duplicate rule IDs within a single suite are rejected."""
        dup_rule_yaml = _suite_yaml(
            "pw-dup",
            """
            - id: same-id
              title: First rule with same-id
              guidance: First declaration of same-id within the suite.
            - id: same-id
              title: Second rule with same-id
              guidance: Duplicate declaration that must raise ValueError.
            """,
        )
        with self.assertRaisesRegex(
            ValueError, "Duplicate rule_id: pw-dup/same-id"
        ):
            suite.load_suite_from_text(dup_rule_yaml)

    def test_load_suite_catalog_merges_and_validates_overrides(self) -> None:
        """Verifies catalog `overrides` prunes replaced base rules."""
        base_path = self._write_yaml(
            "base.yaml",
            _suite_yaml(
                "pw-base",
                """
                - id: keep-me
                  title: Keep this base rule active
                  guidance: Ensure this base rule stays in the catalog.
                - id: replace-me
                  title: Replace this base rule in overlay
                  guidance: Ensure this base rule gets pruned by overrides.
                """,
            ),
        )
        global_overlay_path = self._write_yaml(
            "global_overlay.yaml",
            _suite_yaml(
                "pw-global-overlay",
                """
                - id: global-replacement
                  title: Global replacement rule
                  overrides:
                    - pw-base/replace-me
                  guidance: Global replacement for pw-base/replace-me.
                """,
                scope="'**/*'",
            ),
        )
        catalog = suite.load_suite_catalog([base_path, global_overlay_path])
        self.assertEqual(len(catalog), 2)
        self.assertEqual(len(catalog[0].rules), 1)
        self.assertEqual(catalog[0].rules[0].rule_id, "pw-base/keep-me")
        self.assertEqual(
            catalog[1].rules[0].rule_id, "pw-global-overlay/global-replacement"
        )

        # Module-scoped overrides stay in the catalog for non-overridden paths.
        scoped_overlay_path = self._write_yaml(
            "scoped_overlay.yaml",
            _suite_yaml(
                "pw-overlay",
                """
                - id: custom-replacement
                  title: Custom module-specific rule
                  overrides:
                    - pw-base/replace-me
                  guidance: Module replacement for pw-base/replace-me.
                """,
                scope="'pw_kvs/**/*.cc'",
            ),
        )
        scoped_catalog = suite.load_suite_catalog(
            [base_path, scoped_overlay_path]
        )
        self.assertEqual(len(scoped_catalog[0].rules), 2)

    def test_load_suite_includes_path_on_schema_error(self) -> None:
        """Verifies `load_suite` prefixes validation errors with file path."""
        bad_path = self._write_yaml("bad.yaml", "schema_version: 1\n")
        with self.assertRaisesRegex(ValueError, "bad.yaml"):
            suite.load_suite(bad_path)

    def test_load_suite_catalog_loads_and_rejects_duplicate_suite_id(
        self,
    ) -> None:
        """Verifies `load_suite_catalog` loads suites and rejects dupes."""
        base_path = self._write_yaml(
            "base.yaml",
            _suite_yaml(
                "pw-base",
                """
                - id: keep-me
                  title: Keep this base rule active
                  guidance: Ensure this base rule stays in the catalog.
                """,
            ),
        )
        loaded = suite.load_suite_catalog([base_path])
        self.assertEqual([s.suite_id for s in loaded], ["pw-base"])
        with self.assertRaisesRegex(ValueError, "Duplicate suite_id: pw-base"):
            suite.load_suite_catalog([base_path, base_path])

    def test_load_suite_catalog_rejects_unknown_override_target(self) -> None:
        """Verifies `load_suite_catalog` rejects unknown override targets."""
        base_path = self._write_yaml(
            "base.yaml",
            _suite_yaml(
                "pw-base",
                """
                - id: keep-me
                  title: Keep this base rule active
                  guidance: Ensure this base rule stays in the catalog.
                """,
            ),
        )
        bad_override_path = self._write_yaml(
            "bad_override.yaml",
            _suite_yaml(
                "pw-bad",
                """
                - id: bad-rule
                  title: Overrides nonexistent target
                  overrides:
                    - pw-base/does-not-exist
                  guidance: Should fail catalog validation for unknown target.
                """,
            ),
        )
        with self.assertRaisesRegex(ValueError, "Unknown override target"):
            suite.load_suite_catalog([base_path, bad_override_path])

    def test_load_suite_catalog_rejects_circular_overrides(self) -> None:
        """Verifies `load_suite_catalog` rejects multi-hop override cycles."""
        suite_a = self._write_yaml(
            "suite_a.yaml",
            _suite_yaml(
                "pw-a",
                """
                - id: rule-a
                  title: Rule A overrides Rule B
                  overrides:
                    - pw-b/rule-b
                  guidance: Rule A forms part of a cycle through Rule B and C.
                """,
            ),
        )
        suite_b = self._write_yaml(
            "suite_b.yaml",
            _suite_yaml(
                "pw-b",
                """
                - id: rule-b
                  title: Rule B overrides Rule C
                  overrides:
                    - pw-c/rule-c
                  guidance: Rule B forms part of a cycle through Rule C and A.
                """,
            ),
        )
        suite_c = self._write_yaml(
            "suite_c.yaml",
            _suite_yaml(
                "pw-c",
                """
                - id: rule-c
                  title: Rule C overrides Rule A
                  overrides:
                    - pw-a/rule-a
                  guidance: Rule C closes the override cycle back to Rule A.
                """,
            ),
        )
        with self.assertRaisesRegex(ValueError, "Circular override involving"):
            suite.load_suite_catalog([suite_a, suite_b, suite_c])

    def test_compile_trigger_pattern_uses_multiline(self) -> None:
        """Verifies `^`/`$` trigger anchors match interior lines."""
        pattern = suite.compile_trigger_pattern((r"^\s*assert\s+",))
        self.assertIsNotNone(pattern.search("x = 1\n    assert x > 0\n"))
        self.assertIsNone(pattern.search("x = 1\nvalue = reassert(x)\n"))

    def test_load_suite_rejects_reserved_suite_id(self) -> None:
        """Verifies `verifier` cannot be used as a `suite_id`."""
        body = _suite_yaml(
            "verifier",
            """
            - id: some-rule
              title: Some rule title
              guidance: Verify that reserved suite IDs are rejected cleanly.
            """,
        )
        with self.assertRaisesRegex(ValueError, "reserved"):
            suite.load_suite_from_text(body)

    def test_rule_from_dict_rejects_malformed_types(self) -> None:
        """Verifies `Rule.from_dict` rejects non-bool and bare-string fields."""
        with self.assertRaisesRegex(ValueError, "subtractive"):
            suite.Rule.from_dict({"id": "r1", "subtractive": "false"})
        with self.assertRaisesRegex(ValueError, "scope"):
            suite.Rule.from_dict({"id": "r1", "scope": "**/*.cc"})
        with self.assertRaisesRegex(ValueError, "triggers"):
            suite.Rule.from_dict({"id": "r1", "triggers": [123]})

    def test_load_suite_roots_relative_globs_for_subdir(self) -> None:
        """Verifies `load_suite` roots relative, `./`, and pre-rooted globs."""
        local_path = self._write_yaml(
            "pw_kvs/REVIEW.yaml",
            _suite_yaml(
                "pw-kvs-review",
                """
                - id: flash-check
                  title: Check flash sector alignment
                  scope:
                    - './entry.cc'
                    - 'pw_kvs/already_rooted.cc'
                    - 'pw_kvs'
                  exclude:
                    - '*_test.cc'
                  guidance: Verify flash alignment before writing entry headers.
                """,
                scope="'**/*.cc'",
            ),
        )
        loaded_suite = suite.load_suite(local_path, repo_root=self.tmp_dir)
        self.assertEqual(loaded_suite.scope, ("pw_kvs/**/*.cc",))
        rule = loaded_suite.rules[0]
        self.assertEqual(
            rule.scope,
            ("pw_kvs/entry.cc", "pw_kvs/already_rooted.cc", "pw_kvs"),
        )
        self.assertEqual(rule.exclude, ("pw_kvs/*_test.cc",))
        self.assertTrue(rule.matches_path("pw_kvs/entry.cc"))
        self.assertTrue(rule.matches_path("pw_kvs/already_rooted.cc"))
        self.assertFalse(rule.matches_path("entry.cc"))

    def test_load_suite_catalog_roots_non_global_agents_and_handles_symlinks(
        self,
    ) -> None:
        """Roots `.agents_custom`/skill suites and handles leaf symlinks."""
        rule_yaml = """
            - id: sample-rule
              title: Sample rule title
              guidance: Verify relative glob rooting for local suites.
            """
        custom_path = self._write_yaml(
            ".agents_custom/REVIEW.yaml",
            _suite_yaml("agents-custom", rule_yaml, scope="'**/*.py'"),
        )
        skill_path = self._write_yaml(
            ".agents/skills/demo/REVIEW.yaml",
            _suite_yaml("skill-demo", rule_yaml, scope="'**/*.py'"),
        )
        global_path = self._write_yaml(
            "pw_review/suites/global.yaml",
            _suite_yaml("global-suite", rule_yaml, scope="'**/*.py'"),
        )
        # Simulate a Bazel runfiles leaf symlink pointing outside `repo_root`.
        with tempfile.TemporaryDirectory() as ext_dir:
            ext_target = Path(ext_dir) / "ext.yaml"
            ext_target.write_text(
                _suite_yaml("symlink-local", rule_yaml, scope="'**/*.cc'"),
                encoding="utf-8",
            )
            symlink_path = self.tmp_dir / "pw_foo" / "REVIEW.yaml"
            symlink_path.parent.mkdir(parents=True, exist_ok=True)
            symlink_path.symlink_to(ext_target)

            catalog = {
                s.suite_id: s
                for s in suite.load_suite_catalog(
                    [custom_path, skill_path, global_path, symlink_path],
                    repo_root=self.tmp_dir,
                )
            }
        self.assertEqual(
            catalog["agents-custom"].scope, (".agents_custom/**/*.py",)
        )
        self.assertEqual(
            catalog["skill-demo"].scope, (".agents/skills/demo/**/*.py",)
        )
        self.assertEqual(catalog["global-suite"].scope, ("**/*.py",))
        self.assertEqual(catalog["symlink-local"].scope, ("pw_foo/**/*.cc",))

        unrooted = suite.load_suite(
            global_path, repo_root=self.tmp_dir, root_globs=False
        )
        self.assertEqual(unrooted.scope, ("**/*.py",))

    def test_load_suite_rejects_invalid_local_globs_and_outside_repo(
        self,
    ) -> None:
        """Verifies leading '/', '!', '..' globs and out-of-repo paths fail."""
        rule_yaml = """
            - id: check-item
              title: Check local glob validation
              guidance: Reject invalid local suite globs cleanly.
            """
        for bad_glob in ("/pw_kvs/**", "!generated.cc", "../other/**"):
            with self.subTest(bad_glob=bad_glob):
                bad_path = self._write_yaml(
                    "pw_kvs/REVIEW.yaml",
                    _suite_yaml("pw-bad", rule_yaml, scope=f"'{bad_glob}'"),
                )
                with self.assertRaisesRegex(ValueError, "Invalid local suite"):
                    suite.load_suite(bad_path, repo_root=self.tmp_dir)

        with tempfile.TemporaryDirectory() as other_dir:
            outside = Path(other_dir) / "REVIEW.yaml"
            outside.write_text(
                _suite_yaml("pw-out", rule_yaml, scope="'**/*.cc'"),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "outside repo_root"):
                suite.load_suite(outside, repo_root=self.tmp_dir)


if __name__ == "__main__":
    unittest.main()
