#!/usr/bin/env python3
# Copyright 2020 The Pigweed Authors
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
"""Tests for clang_tidy."""

import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

from pw_toolchain import clang_tidy
from pw_toolchain import clang_tidy_with_include_cleaner


class ClangTidyTest(unittest.TestCase):
    """Unit tests for the clang-tidy wrapper."""

    @mock.patch('subprocess.run', autospec=True)
    def test_source_exclude_filters(self, mock_run):
        # Build the path using joinpath to use OS-appropriate separators on both
        # Windows and Linux.
        source_file = (
            pathlib.Path('..').joinpath('third_party').joinpath('somefile.cc')
        )
        source_root = pathlib.Path('..')
        source_exclude = ['third_party.*']
        extra_args = ['END_OF_INVOKER']
        got = clang_tidy.main(
            False,
            'clang-tidy',
            source_file,
            source_root,
            None,
            source_exclude,
            list(),
            extra_args,
        )

        # Return code is zero.
        self.assertEqual(got, 0)
        # No calls to subprocess: we filtered out the source file.
        self.assertEqual(len(mock_run.mock_calls), 0)

    @mock.patch('subprocess.run', autospec=True)
    def test_source_exclude_does_not_filter(self, mock_run):
        mock_run.return_value.returncode = 0
        source_file = (
            pathlib.Path('..').joinpath('third_party').joinpath('somefile.cc')
        )
        source_root = pathlib.Path('..')
        source_exclude = ['someotherdir.*']
        extra_args = ['END_OF_INVOKER']
        got = clang_tidy.main(
            False,
            'clang-tidy',
            source_file,
            source_root,
            None,
            source_exclude,
            list(),
            extra_args,
        )

        # Return code is zero.
        self.assertEqual(got, 0)
        # One call to subprocess: we did not filter out the source file.
        # There will be more than one mock call because accessing return value
        # attributes also produces mock_calls.
        self.assertGreater(len(mock_run.mock_calls), 0)

    @mock.patch('subprocess.run', autospec=True)
    def test_include_cleaner_exceptions_main(self, mock_run):
        """Verifies include-cleaner exceptions toggle in main."""
        mock_run.return_value.returncode = 0
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            exceptions = root / 'exceptions.txt'
            exceptions.write_text(
                '# comment\npw_rpc/\n\npw_span/cast.cc\n',
                encoding='utf-8',
            )
            clean_file = root / 'pw_status' / 'status.cc'
            clean_file.parent.mkdir(parents=True)
            clean_file.write_text('', encoding='utf-8')
            exempt_file = root / 'pw_rpc' / 'call.cc'
            exempt_file.parent.mkdir(parents=True)
            exempt_file.write_text('', encoding='utf-8')

            got = clang_tidy.main(
                False,
                'clang-tidy',
                clean_file,
                root,
                None,
                [],
                [],
                ['END_OF_INVOKER'],
                include_cleaner_exceptions=exceptions,
            )
            self.assertEqual(got, 0)
            called_cmd = [str(x) for x in mock_run.call_args.args[0]]
            self.assertIn('--checks=misc-include-cleaner', called_cmd)

            mock_run.reset_mock()
            got = clang_tidy.main(
                False,
                'clang-tidy',
                exempt_file,
                root,
                None,
                [],
                [],
                ['END_OF_INVOKER'],
                include_cleaner_exceptions=exceptions,
            )
            self.assertEqual(got, 0)
            called_cmd = [str(x) for x in mock_run.call_args.args[0]]
            self.assertNotIn('--checks=misc-include-cleaner', called_cmd)

    @mock.patch('subprocess.run', autospec=True)
    def test_include_cleaner_exceptions_gn_gen_paths(self, mock_run):
        """Maps GN gen/ outputs back to module paths and skips obj/."""
        mock_run.return_value.returncode = 0
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            out_dir = root / 'out'
            out_dir.mkdir()
            exceptions = root / 'exceptions.txt'
            exceptions.write_text('pw_rpc/\n', encoding='utf-8')

            gen_clean = out_dir / 'gen' / 'pw_status' / 'foo.pb.cc'
            gen_clean.parent.mkdir(parents=True)
            gen_clean.write_text('', encoding='utf-8')

            gen_exempt = out_dir / 'gen' / 'pw_rpc' / 'foo.pb.cc'
            gen_exempt.parent.mkdir(parents=True)
            gen_exempt.write_text('', encoding='utf-8')

            obj_file = out_dir / 'obj' / 'pw_status' / 'foo.cc'
            obj_file.parent.mkdir(parents=True)
            obj_file.write_text('', encoding='utf-8')

            orig_cwd = pathlib.Path.cwd()
            try:
                os.chdir(out_dir)
                got = clang_tidy.main(
                    False,
                    'clang-tidy',
                    gen_clean,
                    root,
                    None,
                    [],
                    [],
                    ['END_OF_INVOKER'],
                    include_cleaner_exceptions=exceptions,
                )
                self.assertEqual(got, 0)
                cmd = [str(x) for x in mock_run.call_args.args[0]]
                self.assertIn('--checks=misc-include-cleaner', cmd)

                for path in (gen_exempt, obj_file):
                    mock_run.reset_mock()
                    got = clang_tidy.main(
                        False,
                        'clang-tidy',
                        path,
                        root,
                        None,
                        [],
                        [],
                        ['END_OF_INVOKER'],
                        include_cleaner_exceptions=exceptions,
                    )
                    self.assertEqual(got, 0)
                    cmd = [str(x) for x in mock_run.call_args.args[0]]
                    self.assertNotIn('--checks=misc-include-cleaner', cmd)
            finally:
                os.chdir(orig_cwd)

    @mock.patch('subprocess.run', autospec=True)
    def test_include_cleaner_exceptions_ancestor_cwd(self, mock_run):
        """Does not suppress misc-include-cleaner when CWD is above root."""
        mock_run.return_value.returncode = 0
        with tempfile.TemporaryDirectory() as tmpdir:
            parent_dir = pathlib.Path(tmpdir)
            root = parent_dir / 'pigweed'
            exceptions = root / 'exceptions.txt'
            exceptions.parent.mkdir(parents=True)
            exceptions.write_text('pw_rpc/\n', encoding='utf-8')

            clean_file = root / 'pw_status' / 'status.cc'
            clean_file.parent.mkdir(parents=True)
            clean_file.write_text('', encoding='utf-8')

            orig_cwd = pathlib.Path.cwd()
            try:
                os.chdir(parent_dir)
                got = clang_tidy.main(
                    False,
                    'clang-tidy',
                    clean_file,
                    root,
                    None,
                    [],
                    [],
                    ['END_OF_INVOKER'],
                    include_cleaner_exceptions=exceptions,
                )
                self.assertEqual(got, 0)
                cmd = [str(x) for x in mock_run.call_args.args[0]]
                self.assertIn('--checks=misc-include-cleaner', cmd)
            finally:
                os.chdir(orig_cwd)


class IncludeCleanerWrapperTest(unittest.TestCase):
    """Unit tests for clang_tidy_with_include_cleaner."""

    def test_load_exceptions(self):
        """Loads non-comment entries from the exceptions file."""
        with tempfile.TemporaryDirectory() as tmpdir:
            path = pathlib.Path(tmpdir) / 'exceptions.txt'
            path.write_text(
                '# header\n\n  pw_rpc/  \n# mid\npw_status/foo.cc\n',
                encoding='utf-8',
            )
            self.assertEqual(
                clang_tidy_with_include_cleaner.load_exceptions(path),
                ('pw_rpc/', 'pw_status/foo.cc'),
            )

    def test_is_exempt_prefix_and_normalization(self):
        """Matches directory/file prefixes without substring collisions."""
        exceptions = ('pw_rpc/', 'pw_span/public/pw_span/cast.h')
        self.assertTrue(
            clang_tidy_with_include_cleaner.is_exempt(
                'pw_rpc/server.cc', exceptions
            )
        )
        self.assertTrue(
            clang_tidy_with_include_cleaner.is_exempt(
                './bazel-out/k8-fastbuild/bin/pw_rpc/gen.pb.cc', exceptions
            )
        )
        self.assertFalse(
            clang_tidy_with_include_cleaner.is_exempt(
                'pw_rpc2/channel.cc', exceptions
            )
        )
        self.assertFalse(
            clang_tidy_with_include_cleaner.is_exempt(
                'bazel-out/k8-fastbuild/bin/pw_span/span.cc', exceptions
            )
        )
        self.assertTrue(
            clang_tidy_with_include_cleaner.is_exempt(
                'pw_span/public/pw_span/cast.h', exceptions
            )
        )
        self.assertTrue(
            clang_tidy_with_include_cleaner.is_exempt(
                'external/+llvm/foo.cc', exceptions
            )
        )
        self.assertTrue(
            clang_tidy_with_include_cleaner.is_exempt(
                r'C:\src\pw_status\status.cc', exceptions
            )
        )

    def test_build_clang_tidy_args_appends_to_checks_when_clean(self):
        """Appends misc-include-cleaner to existing --checks flag."""
        argv = [
            '--config-file=.clang-tidy',
            '--checks=-clang-diagnostic-builtin-macro-redefined',
            '--warnings-as-errors=-clang-diagnostic-builtin-macro-redefined',
            '--export-fixes',
            'out.yaml',
            'pw_status/public/pw_status/try.h',
            '--',
            '-xc++',
        ]
        got = clang_tidy_with_include_cleaner.build_clang_tidy_args(
            argv, ('pw_rpc/',)
        )
        self.assertIn(
            '--checks=-clang-diagnostic-builtin-macro-redefined,'
            'misc-include-cleaner',
            got,
        )

    def test_build_clang_tidy_args_skips_checks_when_exempt(self):
        """Leaves args unchanged for exempted source files."""
        argv = [
            '--config-file=.clang-tidy',
            '--checks=-clang-diagnostic-builtin-macro-redefined',
            '--export-fixes',
            'out.yaml',
            'pw_rpc/call.cc',
            '--',
            '-xc++',
        ]
        got = clang_tidy_with_include_cleaner.build_clang_tidy_args(
            argv, ('pw_rpc/',)
        )
        self.assertEqual(got, argv)

    def test_build_clang_tidy_args_adds_checks_when_missing(self):
        """Adds --checks=misc-include-cleaner when --checks is absent."""
        argv = [
            '--export-fixes',
            'out.yaml',
            'pw_status/status.cc',
            '--',
            '-xc++',
        ]
        got = clang_tidy_with_include_cleaner.build_clang_tidy_args(
            argv, ('pw_rpc/',)
        )
        self.assertEqual(
            got,
            [
                '--export-fixes',
                'out.yaml',
                'pw_status/status.cc',
                '--checks=misc-include-cleaner',
                '--',
                '-xc++',
            ],
        )

    def test_build_clang_tidy_args_noop_on_verify_config(self):
        """Passes --verify-config invocations through unchanged."""
        argv = ['--config-file=.clang-tidy', '--quiet', '--verify-config']
        got = clang_tidy_with_include_cleaner.build_clang_tidy_args(argv, ())
        self.assertEqual(got, argv)

    def test_build_clang_tidy_args_boolean_and_multiple_checks(self):
        """Handles --use-color, --removed-arg, and trailing --checks flags."""
        argv = [
            '--checks=-old-check',
            '--use-color',
            '--removed-arg',
            'exempt_or_ignored_arg',
            '--checks',
            '-trailing-check',
            'pw_status/status.cc',
            '--',
            '-xc++',
        ]
        got = clang_tidy_with_include_cleaner.build_clang_tidy_args(argv, ())
        self.assertEqual(
            got,
            [
                '--checks=-old-check',
                '--use-color',
                '--removed-arg',
                'exempt_or_ignored_arg',
                '--checks',
                '-trailing-check,misc-include-cleaner',
                'pw_status/status.cc',
                '--',
                '-xc++',
            ],
        )

    def test_main_runs_sibling_clang_tidy_and_checks_missing_file(self):
        """Executes sibling clang-tidy binary and errors cleanly if missing."""
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            bin_dir = root / 'bin'
            bin_dir.mkdir()
            wrapper = bin_dir / 'clang-tidy-with-include-cleaner'
            shutil.copyfile(clang_tidy_with_include_cleaner.__file__, wrapper)

            missing = subprocess.run(
                [sys.executable, str(wrapper), 'pw_status/status.cc'],
                cwd=root,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(missing.returncode, 2)
            self.assertIn(
                'missing include-cleaner exceptions file', missing.stderr
            )

            if os.name == 'nt':
                # Windows os.execv cannot execute a POSIX '#!' script stub, and
                # clang-tidy only runs on POSIX hosts in Pigweed.
                return

            exc_file = (
                root
                / 'pw_toolchain'
                / 'clang_tidy_include_cleaner_exceptions.txt'
            )
            exc_file.parent.mkdir(parents=True)
            exc_file.write_text('pw_rpc/\n', encoding='utf-8')

            stub_clang_tidy = bin_dir / 'clang-tidy'
            stub_clang_tidy.write_text(
                '#!/usr/bin/env python3\n'
                'import json, sys\n'
                'print(json.dumps(sys.argv[1:]))\n',
                encoding='utf-8',
            )
            stub_clang_tidy.chmod(0o755)

            clean_run = subprocess.run(
                [
                    sys.executable,
                    str(wrapper),
                    '--use-color',
                    'pw_status/status.cc',
                    '--',
                    '-xc++',
                ],
                cwd=root,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(clean_run.returncode, 0, clean_run.stderr)
            self.assertEqual(
                json.loads(clean_run.stdout),
                [
                    '--use-color',
                    'pw_status/status.cc',
                    '--checks=misc-include-cleaner',
                    '--',
                    '-xc++',
                ],
            )


if __name__ == '__main__':
    unittest.main()
