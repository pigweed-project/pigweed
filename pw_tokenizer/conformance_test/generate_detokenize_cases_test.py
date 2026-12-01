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
"""Unit tests for generate_detokenize_cases."""

from pathlib import Path
import tempfile
import unittest

import generate_detokenize_cases
from generate_detokenize_cases import (
    NormalizedBinaryCase,
    NormalizedDatabaseEntry,
    NormalizedSuite,
    NormalizedTextCase,
)


class GenerateDetokenizeCasesTest(unittest.TestCase):
    """Tests YAML loading, validation, and Rust Jinja filter helpers."""

    def test_rust_opt_string(self) -> None:
        """Verifies Rust optional string formatting."""
        self.assertEqual(
            generate_detokenize_cases.rust_opt_string(None), "None"
        )
        self.assertEqual(
            generate_detokenize_cases.rust_opt_string(""),
            'Some("")',
        )
        self.assertEqual(
            generate_detokenize_cases.rust_opt_string("<[missing token]>"),
            'Some("<[missing token]>")',
        )

    def test_load_suites_normalizes_valid_yaml(self) -> None:
        """Verifies YAML normalization for databases, text, and binary cases."""
        with tempfile.TemporaryDirectory() as tmpdir:
            yaml_path = Path(tmpdir) / "cases.yaml"
            yaml_path.write_text(
                """
suites:
  - name: "sample_suite"
    database:
      - token: 1
        format_string: "One"
      - token: 4294967295
        format_string: "Arg %d"
        domain: "custom"
        date_removed: "2020-01-01"
    text_cases:
      - test_id: "default_prefix"
        input_text: "$AQAAAA=="
        expected_output: "One"
      - test_id: "custom_prefix"
        input_text: "~AQAAAA=="
        expected_output: "One"
        domain: "custom"
        prefix: "~"
    binary_cases:
      - test_id: "bin_str"
        input_data: "\\x01\\x00\\x00\\x00"
        expected_output: "One"
        is_ok: true
      - test_id: "bin_byte_list"
        input_data: [255, 255, 255, 255]
        expected_output: "Arg %d"
        expected_output_with_errors: "Arg <[%d MISSING]>"
        is_ok: false
        domain: "custom"
        expected_remaining_bytes: 0
        expected_decoding_errors: 1
      - test_id: "bin_yaml_bytes_empty_err"
        input_data: !!binary AAAAAA==
        expected_output: ""
        expected_output_with_errors: ""
        is_ok: false
  - name: "empty_suite"
""",
                encoding="utf-8",
            )
            loaded = generate_detokenize_cases.load_suites(yaml_path)
            self.assertEqual(
                loaded,
                [
                    NormalizedSuite(
                        name="sample_suite",
                        database=(
                            NormalizedDatabaseEntry(
                                token=1,
                                format_string="One",
                                domain="",
                                date_removed="",
                            ),
                            NormalizedDatabaseEntry(
                                token=4294967295,
                                format_string="Arg %d",
                                domain="custom",
                                date_removed="2020-01-01",
                            ),
                        ),
                        text_cases=(
                            NormalizedTextCase(
                                test_id="default_prefix",
                                input_text="$AQAAAA==",
                                expected_output="One",
                                domain="",
                                prefix="$",
                            ),
                            NormalizedTextCase(
                                test_id="custom_prefix",
                                input_text="~AQAAAA==",
                                expected_output="One",
                                domain="custom",
                                prefix="~",
                            ),
                        ),
                        binary_cases=(
                            NormalizedBinaryCase(
                                test_id="bin_str",
                                input_data=b"\x01\x00\x00\x00",
                                expected_output="One",
                                expected_output_with_errors=None,
                                is_ok=True,
                                domain="",
                                expected_remaining_bytes=None,
                                expected_decoding_errors=None,
                            ),
                            NormalizedBinaryCase(
                                test_id="bin_byte_list",
                                input_data=b"\xff\xff\xff\xff",
                                expected_output="Arg %d",
                                expected_output_with_errors=(
                                    "Arg <[%d MISSING]>"
                                ),
                                is_ok=False,
                                domain="custom",
                                expected_remaining_bytes=0,
                                expected_decoding_errors=1,
                            ),
                            NormalizedBinaryCase(
                                test_id="bin_yaml_bytes_empty_err",
                                input_data=b"\x00\x00\x00\x00",
                                expected_output="",
                                expected_output_with_errors="",
                                is_ok=False,
                                domain="",
                                expected_remaining_bytes=None,
                                expected_decoding_errors=None,
                            ),
                        ),
                    ),
                    NormalizedSuite(
                        name="empty_suite",
                        database=(),
                        text_cases=(),
                        binary_cases=(),
                    ),
                ],
            )

    def test_load_suites_accepts_empty_suites_list(self) -> None:
        """Verifies an empty suites list loads cleanly."""
        with tempfile.TemporaryDirectory() as tmpdir:
            yaml_path = Path(tmpdir) / "empty_suites.yaml"
            yaml_path.write_text("suites: []\n", encoding="utf-8")
            self.assertEqual(
                generate_detokenize_cases.load_suites(yaml_path), []
            )

    def test_load_suites_accepts_consistent_is_ok_optional_fields(
        self,
    ) -> None:
        """Verifies matching optional fields are accepted when is_ok is true."""
        with tempfile.TemporaryDirectory() as tmpdir:
            yaml_path = Path(tmpdir) / "ok_fields.yaml"
            yaml_path.write_text(
                """
suites:
  - name: "ok_suite"
    binary_cases:
      - test_id: "ok_with_explicit_zero_fields"
        input_data: "\\x01"
        expected_output: "ok"
        expected_output_with_errors: "ok"
        is_ok: true
        expected_remaining_bytes: 0
        expected_decoding_errors: 0
""",
                encoding="utf-8",
            )
            loaded = generate_detokenize_cases.load_suites(yaml_path)
            self.assertEqual(
                loaded,
                [
                    NormalizedSuite(
                        name="ok_suite",
                        database=(),
                        text_cases=(),
                        binary_cases=(
                            NormalizedBinaryCase(
                                test_id="ok_with_explicit_zero_fields",
                                input_data=b"\x01",
                                expected_output="ok",
                                expected_output_with_errors="ok",
                                is_ok=True,
                                domain="",
                                expected_remaining_bytes=0,
                                expected_decoding_errors=0,
                            ),
                        ),
                    ),
                ],
            )

    def test_main_renders_with_rust_opt_string(self) -> None:
        """Verifies main() renders Jinja templates with rust_opt_string."""
        with tempfile.TemporaryDirectory() as tmpdir:
            tmp = Path(tmpdir)
            yaml_path = tmp / "cases.yaml"
            template_path = tmp / "cases.rs.jinja"
            output_path = tmp / "out" / "cases.rs"

            yaml_path.write_text(
                """
suites:
  - name: "demo"
    binary_cases:
      - test_id: "none_err"
        input_data: "\\x01"
        expected_output: "ok"
        is_ok: true
      - test_id: "some_err"
        input_data: ""
        expected_output: ""
        expected_output_with_errors: "<[missing]>"
        is_ok: false
""",
                encoding="utf-8",
            )
            template_path.write_text(
                "{% for s in suites %}\n"
                "{% for bc in s.binary_cases %}\n"
                "{{ bc.test_id }}="
                "{{ bc.expected_output_with_errors | rust_opt_string }}\n"
                "{% endfor %}\n"
                "{% endfor %}\n",
                encoding="utf-8",
            )
            self.assertEqual(
                generate_detokenize_cases.main(
                    [
                        "--yaml",
                        str(yaml_path),
                        "--template",
                        str(template_path),
                        "--output",
                        str(output_path),
                    ]
                ),
                0,
            )

            self.assertEqual(
                output_path.read_text(encoding="utf-8"),
                'none_err=None\nsome_err=Some("<[missing]>")\n',
            )

    def test_load_suites_rejects_invalid_yaml(self) -> None:
        """Verifies schema, identifier, and type validation errors."""
        with tempfile.TemporaryDirectory() as tmpdir:
            yaml_path = Path(tmpdir) / "bad.yaml"
            invalid_docs = [
                ("", "Top-level YAML .* must be a mapping"),
                ("null", "Top-level YAML .* must be a mapping"),
                ("- item", "Top-level YAML .* must be a mapping"),
                (
                    "unknown_top: 1\nsuites: []",
                    "unknown keys: \\['unknown_top'\\]",
                ),
                ("{}", "'suites' .* must be a list"),
                ("suites:\n", "'suites' .* must be a list"),
                ("suites: 123", "'suites' .* must be a list"),
                (
                    "suites:\n  - not_a_mapping",
                    "Expected mapping for suite\\[0\\]",
                ),
                (
                    "suites:\n  - name: s\n    extra: 1",
                    "unknown keys: \\['extra'\\]",
                ),
                ("suites:\n  - database: []", "missing required key 'name'"),
                ("suites:\n  - name: ''", "empty name"),
                ("suites:\n  - name: UpperSuite", "invalid name 'UpperSuite'"),
                ("suites:\n  - name: bad__name", "invalid name 'bad__name'"),
                ("suites:\n  - name: fn", "invalid name 'fn'"),
                ("suites:\n  - name: abstract", "invalid name 'abstract'"),
                (
                    "suites:\n  - name: dup\n  - name: dup",
                    "Duplicate suite name",
                ),
                (
                    "suites:\n  - name: s\n    database: 123",
                    "Expected list .*database",
                ),
                (
                    "suites:\n  - name: s\n    text_cases: null",
                    "Expected list .*text_cases",
                ),
                (
                    "suites:\n  - name: s\n    binary_cases: null",
                    "Expected list .*binary_cases",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    database:\n      - token: 1\n"
                    "        format_string: a\n        extra: 1",
                    "unknown keys: \\['extra'\\]",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    database:\n      - format_string: a",
                    "missing required key 'token'",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    database:\n      - token: true\n"
                    "        format_string: a",
                    "Expected integer",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    database:\n      - token: -1\n"
                    "        format_string: a",
                    "out of range",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    database:\n      - token: 4294967296\n"
                    "        format_string: a",
                    "out of range",
                ),
                (
                    "suites:\n  - name: s\n    database:\n      - token: 1",
                    "missing required key 'format_string'",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    text_cases:\n      - test_id: t1\n"
                    "        input_text: a\n        expected_output: a\n"
                    "        extra: 1",
                    "unknown keys: \\['extra'\\]",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    text_cases:\n      - input_text: a\n"
                    "        expected_output: a",
                    "missing required key 'test_id'",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    text_cases:\n      - test_id: BadId\n"
                    "        input_text: a\n        expected_output: a",
                    "invalid test_id 'BadId'",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    text_cases:\n      - test_id: fn\n"
                    "        input_text: a\n        expected_output: a",
                    "invalid test_id 'fn'",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    text_cases:\n      - test_id: t1\n"
                    "        input_text: a\n        expected_output: a\n"
                    "        prefix: ''",
                    "must be a single character",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    text_cases:\n      - test_id: t1\n"
                    "        input_text: a\n        expected_output: a\n"
                    "        prefix: ab",
                    "must be a single character",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    text_cases:\n      - test_id: dup_id\n"
                    "        input_text: a\n        expected_output: a\n"
                    "    binary_cases:\n      - test_id: dup_id\n"
                    "        input_data: ''\n        expected_output: ''\n"
                    "        is_ok: true",
                    "Duplicate test_id",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: ''\n        expected_output: ''\n"
                    "        is_ok: true\n        extra: 1",
                    "unknown keys: \\['extra'\\]",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        expected_output: ''\n        is_ok: true",
                    "missing required key 'input_data'",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: ''\n        is_ok: true",
                    "missing required key 'expected_output'",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: ''\n        expected_output: ''",
                    "missing required key 'is_ok'",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: '€'\n        expected_output: ''\n"
                    "        is_ok: false",
                    "non-latin-1",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: [-1]\n        expected_output: ''\n"
                    "        is_ok: false",
                    "out of range",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: [256]\n        expected_output: ''\n"
                    "        is_ok: false",
                    "out of range",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: [true]\n        expected_output: ''\n"
                    "        is_ok: false",
                    "expected byte int",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: ['a']\n        expected_output: ''\n"
                    "        is_ok: false",
                    "expected byte int",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: 123\n        expected_output: ''\n"
                    "        is_ok: false",
                    "Unsupported",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: ''\n        expected_output: ''\n"
                    "        is_ok: 'true'",
                    "Expected bool",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: ''\n        expected_output: ''\n"
                    "        is_ok: false\n"
                    "        expected_remaining_bytes: true",
                    "Expected integer",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: ''\n        expected_output: ''\n"
                    "        is_ok: false\n"
                    "        expected_decoding_errors: -1",
                    "out of range",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: ''\n        expected_output: ''\n"
                    "        expected_output_with_errors: null\n"
                    "        is_ok: false",
                    "Expected string",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: ''\n        expected_output: 'ok'\n"
                    "        expected_output_with_errors: 'diff'\n"
                    "        is_ok: true",
                    "expected_output_with_errors must match expected_output "
                    "when is_ok is true",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: ''\n        expected_output: 'ok'\n"
                    "        is_ok: true\n"
                    "        expected_remaining_bytes: 1",
                    "expected_remaining_bytes must be 0 when is_ok is true",
                ),
                (
                    "suites:\n  - name: s\n"
                    "    binary_cases:\n      - test_id: b1\n"
                    "        input_data: ''\n        expected_output: 'ok'\n"
                    "        is_ok: true\n"
                    "        expected_decoding_errors: 1",
                    "expected_decoding_errors must be 0 when is_ok is true",
                ),
            ]
            for bad_yaml, pattern in invalid_docs:
                with self.subTest(bad_yaml=bad_yaml):
                    yaml_path.write_text(bad_yaml, encoding="utf-8")
                    with self.assertRaisesRegex(ValueError, pattern):
                        generate_detokenize_cases.load_suites(yaml_path)


if __name__ == "__main__":
    unittest.main()
