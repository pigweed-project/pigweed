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
"""Tests for gofmt code formatter."""

import importlib.resources
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from format_testing_utils import CapturingToolRunner
from pw_build.runfiles_manager import RunfilesManager
from pw_presubmit.format.go import GofmtFormatter

_TEST_DATA_FILES = importlib.resources.files('pw_presubmit.format.test_data')
_TEST_SRC_FILE = _TEST_DATA_FILES / 'go_test_data.go'
_TEST_GOLDEN = _TEST_DATA_FILES / 'go_test_data_golden.go'
_TEST_MALFORMED = _TEST_DATA_FILES / 'malformed_file.txt'


class TestGofmtFormatter(unittest.TestCase):
    """Tests for the GofmtFormatter."""

    def setUp(self) -> None:
        self.runfiles = RunfilesManager()
        self.runfiles.add_bazel_tool('gofmt', 'pw_presubmit.py.gofmt_runfiles')
        try:
            self.runfiles.add_bootstrapped_tool(
                'gofmt', 'gofmt', from_shell_path=True
            )
        except FileNotFoundError:
            self.skipTest('gofmt is not available on PATH')
        self.tool_runner = CapturingToolRunner(
            {'gofmt': self.runfiles['gofmt']}
        )

    def _gofmt_path(self) -> str:
        return str(self.runfiles['gofmt'])

    def test_check_file(self) -> None:
        """Tests that a formatting check produces the formatted result."""
        formatter = GofmtFormatter()
        formatter.run_tool = self.tool_runner

        result = formatter.format_file_in_memory(
            Path(_TEST_SRC_FILE.name), _TEST_SRC_FILE.read_bytes()
        )
        self.assertTrue(result.ok)
        self.assertIsNone(result.error_message)
        self.assertMultiLineEqual(
            result.formatted_file_contents.decode(), _TEST_GOLDEN.read_text()
        )
        self.assertEqual(
            self.tool_runner.command_history.pop(0),
            self._gofmt_path(),
        )

    def test_check_file_error(self) -> None:
        """Tests that a malformed Go file propagates an error."""
        formatter = GofmtFormatter()
        formatter.run_tool = self.tool_runner

        result = formatter.format_file_in_memory(
            Path(_TEST_MALFORMED.name), _TEST_MALFORMED.read_bytes()
        )
        self.assertFalse(result.ok)
        self.assertEqual(result.formatted_file_contents, b'')
        self.assertIsNotNone(result.error_message)
        self.assertIn('illegal character', result.error_message or '')
        self.assertEqual(
            self.tool_runner.command_history.pop(0),
            self._gofmt_path(),
        )

    def test_fix_file(self) -> None:
        """Tests that formatting is properly applied to files."""
        formatter = GofmtFormatter()
        formatter.run_tool = self.tool_runner

        with TemporaryDirectory() as temp_dir:
            file_to_fix = Path(temp_dir) / _TEST_SRC_FILE.name
            file_to_fix.write_bytes(_TEST_SRC_FILE.read_bytes())

            malformed_file = Path(temp_dir) / _TEST_MALFORMED.name
            malformed_file.write_bytes(_TEST_MALFORMED.read_bytes())

            errors = list(formatter.format_files([file_to_fix, malformed_file]))

            self.assertEqual(
                self.tool_runner.command_history.pop(0),
                ' '.join(
                    (
                        self._gofmt_path(),
                        '-w',
                        str(file_to_fix),
                        str(malformed_file),
                    )
                ),
            )
            self.assertEqual(
                self.tool_runner.command_history.pop(0),
                ' '.join(
                    (
                        self._gofmt_path(),
                        '-w',
                        str(file_to_fix),
                    )
                ),
            )
            self.assertEqual(
                self.tool_runner.command_history.pop(0),
                ' '.join(
                    (
                        self._gofmt_path(),
                        '-w',
                        str(malformed_file),
                    )
                ),
            )

            self.assertMultiLineEqual(
                file_to_fix.read_text(), _TEST_GOLDEN.read_text()
            )

            self.assertEqual(len(errors), 1)
            for file_path, error in errors:
                self.assertEqual(file_path, malformed_file)
                self.assertFalse(error.ok)
                self.assertIn('illegal character', error.error_message or '')


if __name__ == '__main__':
    unittest.main()
