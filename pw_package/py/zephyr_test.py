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
"""Tests for pw_package.packages.zephyr."""

from pathlib import Path
import tempfile
import unittest
from unittest import mock

from pw_package.packages.zephyr import Zephyr


class TestZephyr(unittest.TestCase):
    """Tests for Zephyr package installation."""

    @mock.patch('pw_package.packages.zephyr.subprocess.check_call')
    @mock.patch.object(Zephyr, '_Zephyr__populate_download_cache_from_cipd')
    @mock.patch('pw_package.git_repo.GitRepo.install')
    def test_install_comments_out_incompatible_requirements(
        self,
        _mock_super_install: mock.MagicMock,
        _mock_populate_cache: mock.MagicMock,
        mock_check_call: mock.MagicMock,
    ) -> None:
        """Verifies Zephyr install comments out incompatible dependencies."""
        with tempfile.TemporaryDirectory() as tmp_dir:
            pkg_path = Path(tmp_dir) / 'zephyr'
            scripts_dir = pkg_path / 'scripts'
            scripts_dir.mkdir(parents=True)

            req_extras = scripts_dir / 'requirements-extras.txt'
            req_extras.write_text(
                '# EXTRAS\nspsdk\nwest>=0.14.0\n', encoding='utf-8'
            )

            req_compliance = scripts_dir / 'requirements-compliance.txt'
            req_compliance.write_text(
                '# COMPLIANCE\n'
                'clang-format>=15.0.0\n'
                'pylint>=4.0.9\n'
                'ruff==0.14.2\n'
                'tree-sitter-cmake\n'
                'yamllint\n',
                encoding='utf-8',
            )

            Zephyr().install(pkg_path)

            self.assertEqual(
                req_extras.read_text(encoding='utf-8'),
                '# EXTRAS\n# spsdk\nwest>=0.14.0\n',
            )
            self.assertEqual(
                req_compliance.read_text(encoding='utf-8'),
                '# COMPLIANCE\n'
                'clang-format>=15.0.0\n'
                '# pylint>=4.0.9\n'
                'ruff==0.14.2\n'
                '# tree-sitter-cmake\n'
                'yamllint\n',
            )
            mock_check_call.assert_called_once()


if __name__ == '__main__':
    unittest.main()
