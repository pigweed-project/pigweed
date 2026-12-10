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
"""Tests for pw_package.package_manager."""

import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock

from pw_package.package_manager import ensure_go_in_env


class TestEnsureGoInEnv(unittest.TestCase):
    """Tests for ensure_go_in_env."""

    def test_uses_existing_go_on_path(self):
        with (
            mock.patch.dict(os.environ, {'PATH': '/usr/bin'}, clear=True),
            mock.patch(
                'pw_package.package_manager.shutil.which',
                return_value='/usr/bin/go',
            ) as mock_which,
            mock.patch(
                'pw_package.package_manager.subprocess.check_call'
            ) as mock_call,
        ):
            with tempfile.TemporaryDirectory() as tmp_dir:
                env = ensure_go_in_env(Path(tmp_dir))

        self.assertEqual(env['PATH'], '/usr/bin')
        mock_which.assert_called_once_with('go', path='/usr/bin')
        mock_call.assert_not_called()

    def test_uses_cached_go_in_package_root(self):
        with tempfile.TemporaryDirectory() as tmp_dir:
            pkg_root = Path(tmp_dir)
            go_bin = pkg_root / 'go' / 'bin'
            go_bin.mkdir(parents=True)

            def which_side_effect(cmd, path=None):
                if cmd == 'go' and path == str(go_bin):
                    return str(go_bin / 'go')
                return None

            with (
                mock.patch.dict(os.environ, {'PATH': '/usr/bin'}, clear=True),
                mock.patch(
                    'pw_package.package_manager.shutil.which',
                    side_effect=which_side_effect,
                ),
                mock.patch(
                    'pw_package.package_manager.subprocess.check_call'
                ) as mock_call,
            ):
                env = ensure_go_in_env(pkg_root)

        self.assertEqual(
            env['PATH'],
            os.pathsep.join([str(go_bin), str(pkg_root / 'go'), '/usr/bin']),
        )
        mock_call.assert_not_called()

    def test_installs_go_via_cipd_when_missing(self):
        """Installs Go from CIPD when not found on PATH or in package_root."""
        with tempfile.TemporaryDirectory() as tmp_dir:
            pkg_root = Path(tmp_dir)
            go_root = pkg_root / 'go'

            def which_side_effect(cmd, path=None):
                if cmd == 'cipd' and path == '/cipd':
                    return '/cipd/cipd'
                return None

            def check_call_side_effect(args):
                if args[1] == 'install':
                    (go_root / 'bin').mkdir(parents=True, exist_ok=True)

            with (
                mock.patch.dict(
                    os.environ,
                    {
                        'PATH': '/usr/bin',
                        'PW_CIPD_INSTALL_DIR': '/cipd',
                        'PW_CIPD_SERVICE_ACCOUNT_JSON': '/sa.json',
                    },
                    clear=True,
                ),
                mock.patch(
                    'pw_package.package_manager.shutil.which',
                    side_effect=which_side_effect,
                ),
                mock.patch(
                    'pw_package.package_manager.subprocess.check_call',
                    side_effect=check_call_side_effect,
                ) as mock_call,
            ):
                env = ensure_go_in_env(pkg_root)

        self.assertEqual(
            mock_call.call_args_list,
            [
                mock.call(['/cipd/cipd', 'init', '-force', str(go_root)]),
                mock.call(
                    [
                        '/cipd/cipd',
                        'install',
                        'infra/3pp/tools/go/${platform}',
                        '-root',
                        str(go_root),
                        '-force',
                        '-service-account-json',
                        '/sa.json',
                    ]
                ),
            ],
        )
        self.assertEqual(
            env['PATH'],
            os.pathsep.join([str(go_root / 'bin'), str(go_root), '/usr/bin']),
        )

    def test_raises_when_neither_go_nor_cipd_found(self):
        with tempfile.TemporaryDirectory() as tmp_dir:
            with (
                mock.patch.dict(os.environ, {'PATH': '/usr/bin'}, clear=True),
                mock.patch(
                    'pw_package.package_manager.shutil.which',
                    return_value=None,
                ),
            ):
                with self.assertRaises(FileNotFoundError):
                    ensure_go_in_env(Path(tmp_dir))


if __name__ == '__main__':
    unittest.main()
