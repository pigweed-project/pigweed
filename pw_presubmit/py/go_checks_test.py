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
"""Unit tests for go_checks.py."""

import pathlib
import shutil
import tempfile
import unittest
from unittest import mock

from pw_presubmit import build, go_checks, presubmit, presubmit_context


class GoFileFilterTest(unittest.TestCase):
    """Tests for GO_FILE_FILTER."""

    def test_matches_go_sources_and_manifests(self) -> None:
        self.assertTrue(go_checks.GO_FILE_FILTER.matches('go.mod'))
        self.assertTrue(go_checks.GO_FILE_FILTER.matches('go.sum'))
        self.assertTrue(go_checks.GO_FILE_FILTER.matches('sub/go.mod'))
        self.assertTrue(go_checks.GO_FILE_FILTER.matches('pw_ghish/root.go'))

    def test_excludes_unrelated_and_test_data(self) -> None:
        self.assertFalse(go_checks.GO_FILE_FILTER.matches('README.md'))
        self.assertFalse(go_checks.GO_FILE_FILTER.matches('pw_foo/foo.cc'))
        self.assertFalse(go_checks.GO_FILE_FILTER.matches('mygo.mod'))
        self.assertFalse(
            go_checks.GO_FILE_FILTER.matches(
                'pw_presubmit/py/pw_presubmit/format/test_data/go_test_data.go'
            )
        )


# pylint: disable=protected-access
class GoChecksTest(unittest.TestCase):
    """Tests for go_vulncheck and go_licenses presubmit checks."""

    def setUp(self) -> None:
        self.temp_dir = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.temp_dir.name) / 'repo'
        self.root.mkdir()
        (self.root / 'MODULE.bazel').write_text(
            'module(name = "test")\n', encoding='utf-8'
        )
        self.output_dir = pathlib.Path(self.temp_dir.name) / 'out'
        go_mod = self.root / 'go.mod'
        go_mod.write_text('module pigweed.dev\n', encoding='utf-8')
        self.ctx = presubmit_context.PresubmitContext.create_for_testing(
            root=self.root,
            repos=(self.root,),
            output_dir=self.output_dir,
            paths=(go_mod,),
            all_paths=(go_mod,),
        )

    def tearDown(self) -> None:
        self.temp_dir.cleanup()

    @mock.patch.object(shutil, 'which', return_value='/usr/bin/bazel')
    @mock.patch.object(build, 'bazel', autospec=True)
    def test_go_vulncheck_passes_via_bazel(
        self, mock_bazel: mock.MagicMock, _mock_which: mock.MagicMock
    ) -> None:
        result = go_checks.go_vulncheck(self.ctx)
        self.assertEqual(result, presubmit.PresubmitResult.PASS)
        mock_bazel.assert_called_once()
        self.assertEqual(
            mock_bazel.call_args.args,
            (
                self.ctx,
                'run',
                '@io_bazel_rules_go//go',
                '--',
                'run',
                go_checks.GOVULNCHECK_PACKAGE,
                '-test',
                './pw_ghish/...',
                './pw_grpc/gen/...',
            ),
        )
        self.assertEqual(
            mock_bazel.call_args.kwargs['stdout'].name,
            str(self.output_dir / 'govulncheck.stdout'),
        )

    @mock.patch.object(shutil, 'which', return_value='/usr/bin/bazel')
    @mock.patch.object(build, 'bazel', autospec=True)
    def test_go_vulncheck_reports_failure(
        self, mock_bazel: mock.MagicMock, _mock_which: mock.MagicMock
    ) -> None:
        def fail_with_vuln(_ctx, *_args, stdout=None, **_kwargs) -> None:
            if stdout is not None:
                stdout.write('Vulnerability #1: GO-2026-0001\n')
                stdout.flush()
            raise presubmit.PresubmitFailure

        mock_bazel.side_effect = fail_with_vuln
        result = go_checks.go_vulncheck(self.ctx)
        self.assertEqual(result, presubmit.PresubmitResult.FAIL)
        self.assertEqual(len(self.ctx._failures), 1)
        self.assertIn('GO-2026-0001', str(self.ctx._failures[0]))

    @mock.patch.object(shutil, 'which', return_value='/usr/bin/bazel')
    @mock.patch.object(build, 'bazel', autospec=True)
    def test_go_vulncheck_reports_fallback_when_stdout_empty(
        self, mock_bazel: mock.MagicMock, _mock_which: mock.MagicMock
    ) -> None:
        mock_bazel.side_effect = presubmit.PresubmitFailure
        result = go_checks.go_vulncheck(self.ctx)
        self.assertEqual(result, presubmit.PresubmitResult.FAIL)
        self.assertEqual(len(self.ctx._failures), 1)
        self.assertIn('govulncheck.stdout', str(self.ctx._failures[0]))

    @mock.patch.object(shutil, 'which', return_value='/usr/bin/bazel')
    @mock.patch.object(build, 'bazel', autospec=True)
    def test_go_vulncheck_does_not_duplicate_bazel_parser_failure(
        self, mock_bazel: mock.MagicMock, _mock_which: mock.MagicMock
    ) -> None:
        def fail_already_recorded(ctx, *_args, stdout=None, **_kwargs) -> None:
            if stdout is not None:
                stdout.write('ERROR: bazel run failed\n')
                stdout.flush()
            ctx.fail('ERROR: bazel run failed')
            raise presubmit.PresubmitFailure

        mock_bazel.side_effect = fail_already_recorded
        result = go_checks.go_vulncheck(self.ctx)
        self.assertEqual(result, presubmit.PresubmitResult.FAIL)
        self.assertEqual(len(self.ctx._failures), 1)

    @mock.patch.object(shutil, 'which', return_value='/usr/bin/bazel')
    @mock.patch.object(build, 'bazel', autospec=True)
    def test_go_licenses_passes_via_bazel(
        self, mock_bazel: mock.MagicMock, _mock_which: mock.MagicMock
    ) -> None:
        result = go_checks.go_licenses(self.ctx)
        self.assertEqual(result, presubmit.PresubmitResult.PASS)
        mock_bazel.assert_called_once()
        expected_licenses = ','.join(go_checks.DEFAULT_ALLOWED_LICENSES)
        self.assertEqual(
            mock_bazel.call_args.args,
            (
                self.ctx,
                'run',
                '@io_bazel_rules_go//go',
                '--',
                'run',
                go_checks.GO_LICENSES_PACKAGE,
                'check',
                '--include_tests',
                f'--allowed_licenses={expected_licenses}',
                './pw_ghish/...',
                './pw_grpc/gen/...',
            ),
        )
        self.assertEqual(
            mock_bazel.call_args.kwargs['stdout'].name,
            str(self.output_dir / 'go_licenses.stdout'),
        )

    @mock.patch.object(shutil, 'which', return_value='/usr/bin/bazel')
    @mock.patch.object(build, 'bazel', autospec=True)
    def test_go_licenses_reports_forbidden_license(
        self, mock_bazel: mock.MagicMock, _mock_which: mock.MagicMock
    ) -> None:
        def fail_with_license(_ctx, *_args, stdout=None, **_kwargs) -> None:
            if stdout is not None:
                stdout.write('Forbidden license GPL-3.0 in example.com/pkg\n')
                stdout.flush()
            raise presubmit.PresubmitFailure

        mock_bazel.side_effect = fail_with_license
        result = go_checks.go_licenses(self.ctx)
        self.assertEqual(result, presubmit.PresubmitResult.FAIL)
        self.assertEqual(len(self.ctx._failures), 1)
        self.assertIn('GPL-3.0', str(self.ctx._failures[0]))

    @mock.patch.object(
        shutil,
        'which',
        side_effect=lambda name: '/usr/bin/go' if name == 'go' else None,
    )
    @mock.patch.object(presubmit, 'call', autospec=True)
    def test_falls_back_to_system_go_without_bazel(
        self, mock_call: mock.MagicMock, _mock_which: mock.MagicMock
    ) -> None:
        check = go_checks.vulncheck_presubmit_check(packages=('./pkg/...',))
        result = check(self.ctx)
        self.assertEqual(result, presubmit.PresubmitResult.PASS)
        mock_call.assert_called_once()
        self.assertEqual(
            mock_call.call_args.args,
            (
                '/usr/bin/go',
                'run',
                go_checks.GOVULNCHECK_PACKAGE,
                '-test',
                './pkg/...',
            ),
        )
        self.assertEqual(mock_call.call_args.kwargs['cwd'], self.root)
        self.assertEqual(
            mock_call.call_args.kwargs['tee'].name,
            str(self.output_dir / 'govulncheck.stdout'),
        )

    @mock.patch.object(
        shutil,
        'which',
        side_effect=lambda name: f'/usr/bin/{name}',
    )
    @mock.patch.object(presubmit, 'call', autospec=True)
    def test_falls_back_to_system_go_outside_bazel_workspace(
        self, mock_call: mock.MagicMock, _mock_which: mock.MagicMock
    ) -> None:
        (self.root / 'MODULE.bazel').unlink()

        def fail_with_vuln(*_args, tee=None, **_kwargs) -> None:
            if tee is not None:
                tee.write('Vulnerability #1: GO-2026-0002\n')
            raise presubmit.PresubmitFailure

        mock_call.side_effect = fail_with_vuln
        check = go_checks.vulncheck_presubmit_check(packages=('./pkg/...',))
        result = check(self.ctx)
        self.assertEqual(result, presubmit.PresubmitResult.FAIL)
        self.assertEqual(len(self.ctx._failures), 1)
        self.assertIn('GO-2026-0002', str(self.ctx._failures[0]))

    @mock.patch.object(shutil, 'which', return_value=None)
    def test_fails_when_neither_bazel_nor_go_found(
        self, _mock_which: mock.MagicMock
    ) -> None:
        result = go_checks.go_vulncheck(self.ctx)
        self.assertEqual(result, presubmit.PresubmitResult.FAIL)
        self.assertTrue(
            any('Could not find bazel' in str(f) for f in self.ctx._failures)
        )

    def test_empty_packages_raises_value_error(self) -> None:
        with self.assertRaisesRegex(ValueError, 'packages'):
            go_checks.vulncheck_presubmit_check(packages=())
        with self.assertRaisesRegex(ValueError, 'packages'):
            go_checks.licenses_presubmit_check(
                packages=(), allowed_licenses=('Apache-2.0',)
            )

    def test_empty_allowed_licenses_raises_value_error(self) -> None:
        with self.assertRaisesRegex(ValueError, 'allowed_licenses'):
            go_checks.licenses_presubmit_check(
                packages=('./pkg/...',), allowed_licenses=()
            )

    def test_program_filter_wiring(self) -> None:
        program = presubmit.Program(
            'test', (go_checks.go_vulncheck, go_checks.go_licenses)
        )
        readme = self.root / 'README.md'
        readme.write_text('hello\n', encoding='utf-8')
        self.assertEqual(program.filter(self.root, (readme,)), ())

        go_mod = self.root / 'go.mod'
        filtered = program.filter(self.root, (go_mod, readme))
        self.assertEqual(
            [(fc.name, list(fc.paths)) for fc in filtered],
            [('go_vulncheck', [go_mod]), ('go_licenses', [go_mod])],
        )


if __name__ == '__main__':
    unittest.main()
