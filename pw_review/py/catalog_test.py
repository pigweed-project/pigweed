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
"""Integration tests validating checked-in review suite YAML files."""

from __future__ import annotations

import operator
from pathlib import Path
import unittest

from pw_review import suite


class CatalogTest(unittest.TestCase):
    """Validates checked-in Pigweed review suite files packaged as test data."""

    def test_load_checked_in_suites(self) -> None:
        """Validates live `pw_cpp_core.yaml` and checked-in suite catalog."""
        suites_dir = suite.GLOBAL_SUITES_REL_DIR
        suite_path = suites_dir / "pw_cpp_core.yaml"
        cpp_suite = suite.load_suite(suite_path)
        self.assertEqual(cpp_suite.suite_id, "pw-cpp-core")
        self.assertEqual(len(cpp_suite.sections), 5)
        self.assertEqual(len(cpp_suite.rules), 10)
        self.assertTrue(
            suite.GlobMatcher(cpp_suite.scope).matches("pw_kvs/flash_memory.cc")
        )

        all_paths = sorted(suites_dir.glob("*.yaml"))
        catalog = suite.load_suite_catalog(all_paths)
        suite_ids = list(map(operator.attrgetter("suite_id"), catalog))
        self.assertEqual(len(suite_ids), 15)
        self.assertIn("pw-ai-artifacts", suite_ids)
        self.assertIn("pw-cpp-core", suite_ids)

    def test_load_checked_in_risk_yaml_files(self) -> None:
        """Validates checked-in root and module `RISK.yaml` files."""
        risk_paths = [
            Path("RISK.yaml"),
            Path("pw_kvs/RISK.yaml"),
            Path("pw_review/RISK.yaml"),
        ]
        catalog = suite.load_suite_catalog(risk_paths, repo_root=Path("."))
        self.assertEqual(
            [s.suite_id for s in catalog],
            ["root-risk", "pw-kvs-risk", "pw-review-risk"],
        )
        reviewer_risk = catalog[2]
        schema_rule = reviewer_risk.rules[0]
        self.assertTrue(
            schema_rule.matches_path("pw_review/py/pw_review/cli/commands.py")
        )
        self.assertFalse(schema_rule.matches_path("pw_review/docs.rst"))
        self.assertTrue(
            schema_rule.matches_changed_text("_RESPOND_INPUT_SCHEMA = {}")
        )


if __name__ == "__main__":
    unittest.main()
