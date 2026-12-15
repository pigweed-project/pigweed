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
"""Tests for bazel_pip_cache_action, upstream wrapper, and GNI export."""

# pylint: disable=protected-access

import io
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

from pw_env_setup import bazel_pip_cache_action as action
from pw_env_setup import environment, gni_visitor
from pw_env_setup import (
    pigweed_upstream_bazel_pip_cache_action as upstream_action,
)


def _write_bep(path: Path, events: list[dict]) -> None:
    path.write_text(
        '\n'.join(json.dumps(ev) for ev in events) + '\n',
        encoding='utf-8',
    )


class PlatformAndTargetHelpersTest(unittest.TestCase):
    """Tests for platform alias normalization and target resolution."""

    def test_lockfiles_normalize_arch_aliases_and_resolve_relative(
        self,
    ) -> None:
        lockfiles: dict[tuple[str, str], action.LockfileSpec] = {
            ('darwin', 'arm64'): Path('locks/darwin.txt'),
            ('windows', 'x86_64'): ['locks/win_a.txt', 'locks/win_b.txt'],
        }
        root = Path('/workspace')
        self.assertEqual(
            action._lockfiles_for_host(
                lockfiles, root, system='Darwin', machine='aarch64'
            ),
            [Path('/workspace/locks/darwin.txt')],
        )
        self.assertEqual(
            action._lockfiles_for_host(
                lockfiles, root, system='Windows', machine='AMD64'
            ),
            [
                Path('/workspace/locks/win_a.txt'),
                Path('/workspace/locks/win_b.txt'),
            ],
        )
        self.assertIsNone(
            action._lockfiles_for_host(
                lockfiles, root, system='Darwin', machine='x86_64'
            )
        )

    def test_resolve_target_supports_static_template_and_callable(self) -> None:
        self.assertEqual(
            action._resolve_target('//tools:wheels', '3.11'),
            '//tools:wheels',
        )
        self.assertEqual(
            action._resolve_target(
                '//tools:wheels_{version}_{version_nodot}', '3.13'
            ),
            '//tools:wheels_3.13_313',
        )
        self.assertEqual(
            action._resolve_target(lambda v: f'//custom:{v}', '3.14'),
            '//custom:3.14',
        )


class FileUriToPathTest(unittest.TestCase):
    """Tests for _file_uri_to_path."""

    def test_posix_uri(self) -> None:
        self.assertEqual(
            action._file_uri_to_path(
                'file:///tmp/wheels/foo-1.0-py3-none-any.whl',
                is_windows=False,
            ),
            Path('/tmp/wheels/foo-1.0-py3-none-any.whl'),
        )

    def test_percent_encoded_spaces(self) -> None:
        self.assertEqual(
            action._file_uri_to_path(
                'file:///tmp/my%20dir/foo-1.0-py3-none-any.whl',
                is_windows=False,
            ),
            Path('/tmp/my dir/foo-1.0-py3-none-any.whl'),
        )

    def test_windows_drive_uri(self) -> None:
        self.assertEqual(
            action._file_uri_to_path(
                'file:///C:/Users/dev/foo-1.0-py3-none-any.whl',
                is_windows=True,
            ),
            Path('C:/Users/dev/foo-1.0-py3-none-any.whl'),
        )

    def test_windows_unc_uri(self) -> None:
        self.assertEqual(
            action._file_uri_to_path(
                'file://server/share/foo-1.0-py3-none-any.whl',
                is_windows=True,
            ),
            Path(r'\\server\share\foo-1.0-py3-none-any.whl'),
        )

    def test_non_file_scheme_returns_none(self) -> None:
        self.assertIsNone(
            action._file_uri_to_path('https://example.com/foo.whl')
        )


class ExtractWheelPathsFromBepTest(unittest.TestCase):
    """Tests for _extract_wheel_paths_from_bep."""

    def test_extracts_nested_default_output_group_wheels(self) -> None:
        """Follows nested default output group fileSets and ignores others."""
        target = '//pw_env_setup/bazel/upstream_wheels:python_wheels_311'
        with tempfile.TemporaryDirectory() as tmp:
            bep = Path(tmp) / 'bep.json'
            _write_bep(
                bep,
                [
                    {
                        'id': {'namedSet': {'id': '1'}},
                        'namedSetOfFiles': {
                            'files': [
                                {'uri': 'file:///cache/b-2.0-py3-none-any.whl'},
                                {'uri': 'file:///cache/ignored.txt'},
                            ],
                        },
                    },
                    {
                        'id': {'namedSet': {'id': '0'}},
                        'namedSetOfFiles': {
                            'files': [
                                {'uri': 'file:///cache/a-1.0-py3-none-any.whl'},
                            ],
                            'fileSets': [{'id': '1'}],
                        },
                    },
                    {
                        'id': {'namedSet': {'id': '99'}},
                        'namedSetOfFiles': {
                            'files': [
                                {
                                    'uri': (
                                        'file:///cache/'
                                        'unrelated-9.0-py3-none-any.whl'
                                    )
                                },
                            ],
                        },
                    },
                    {
                        'id': {'targetCompleted': {'label': f'@@{target}'}},
                        'completed': {
                            'success': True,
                            'outputGroup': [
                                {'name': 'default', 'fileSets': [{'id': '0'}]},
                                {'name': 'other', 'fileSets': [{'id': '99'}]},
                            ],
                        },
                    },
                ],
            )
            result = action._extract_wheel_paths_from_bep(
                bep, target, is_windows=False
            )
        self.assertEqual(
            result,
            [
                Path('/cache/a-1.0-py3-none-any.whl'),
                Path('/cache/b-2.0-py3-none-any.whl'),
            ],
        )

    def test_raises_when_target_failed(self) -> None:
        target = '//pw_env_setup/bazel/upstream_wheels:python_wheels_311'
        with tempfile.TemporaryDirectory() as tmp:
            bep = Path(tmp) / 'bep.json'
            _write_bep(
                bep,
                [
                    {
                        'id': {'targetCompleted': {'label': target}},
                        'completed': {'success': False},
                    }
                ],
            )
            with self.assertRaises(RuntimeError):
                action._extract_wheel_paths_from_bep(bep, target)

    def test_raises_when_target_missing(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            bep = Path(tmp) / 'bep.json'
            _write_bep(bep, [])
            with self.assertRaises(RuntimeError):
                action._extract_wheel_paths_from_bep(
                    bep,
                    '//pw_env_setup/bazel/upstream_wheels:python_wheels_311',
                )


class SyncAndStampTest(unittest.TestCase):
    """Tests for _sync_wheels, _write_stamp, and _is_cache_up_to_date."""

    def test_sync_hardlinks_and_prunes_stale_wheels(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            src_dir = Path(tmp) / 'src'
            cache_dir = Path(tmp) / 'pip_cache'
            src_dir.mkdir()
            cache_dir.mkdir()

            whl_a = src_dir / 'a-1.0-py3-none-any.whl'
            whl_a.write_bytes(b'wheel-a')
            stale = cache_dir / 'old-0.1-py3-none-any.whl'
            stale.write_bytes(b'old')

            synced = action._sync_wheels([whl_a], cache_dir)
            self.assertEqual(synced, ['a-1.0-py3-none-any.whl'])
            self.assertFalse(stale.exists())
            dst_a = cache_dir / 'a-1.0-py3-none-any.whl'
            self.assertTrue(dst_a.is_file())
            self.assertTrue(os.path.samefile(whl_a, dst_a))

    def test_sync_falls_back_to_copy_on_link_error(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            src_dir = Path(tmp) / 'src'
            cache_dir = Path(tmp) / 'pip_cache'
            src_dir.mkdir()

            whl_a = src_dir / 'a-1.0-py3-none-any.whl'
            whl_a.write_bytes(b'wheel-a-bytes')

            with mock.patch.object(
                action.os, 'link', side_effect=OSError('EXDEV')
            ):
                synced = action._sync_wheels([whl_a], cache_dir)

            self.assertEqual(synced, ['a-1.0-py3-none-any.whl'])
            dst_a = cache_dir / 'a-1.0-py3-none-any.whl'
            self.assertEqual(dst_a.read_bytes(), b'wheel-a-bytes')

    def test_sync_replaces_dangling_symlink(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            src_dir = Path(tmp) / 'src'
            cache_dir = Path(tmp) / 'pip_cache'
            src_dir.mkdir()
            cache_dir.mkdir()

            whl_a = src_dir / 'a-1.0-py3-none-any.whl'
            whl_a.write_bytes(b'wheel-a')
            dangling = cache_dir / 'a-1.0-py3-none-any.whl'
            try:
                dangling.symlink_to(Path(tmp) / 'nonexistent.whl')
            except OSError:
                self.skipTest('symlinks not supported on this platform')

            action._sync_wheels([whl_a], cache_dir)
            self.assertTrue(dangling.is_file())
            self.assertEqual(dangling.read_bytes(), b'wheel-a')

    def test_stamp_validation(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            cache_dir = Path(tmp) / 'pip_cache'
            cache_dir.mkdir()
            whl = cache_dir / 'pkg-1.0-py3-none-any.whl'
            whl.write_bytes(b'data')

            action._write_stamp(cache_dir, 'abc123', [whl.name])
            self.assertTrue(action._is_cache_up_to_date(cache_dir, 'abc123'))
            self.assertFalse(action._is_cache_up_to_date(cache_dir, 'other'))

            # Deleting an expected wheel invalidates the cache.
            whl.unlink()
            self.assertFalse(action._is_cache_up_to_date(cache_dir, 'abc123'))


def _setup_upstream_workspace(tmp: str) -> tuple[Path, Path, Path]:
    pw_root = Path(tmp) / 'pigweed'
    env_root = Path(tmp) / 'environment'
    lock_dir = pw_root / upstream_action._LOCKFILE_REL_DIR
    lock_dir.mkdir(parents=True)
    lockfile = lock_dir / 'upstream_requirements_linux_lock.txt'
    lockfile.write_text('foo==1.0.0\n', encoding='utf-8')
    env_root.mkdir(parents=True)
    return pw_root, env_root, lockfile


def _make_env(
    pw_root: Path,
    env_root: Path,
    project_root: Path | None = None,
) -> environment.Environment:
    env = environment.Environment()
    env.set('PW_ROOT', str(pw_root))
    env.set('PW_PROJECT_ROOT', str(project_root or pw_root))
    env.set('_PW_ACTUAL_ENVIRONMENT_ROOT', str(env_root))
    return env


def _make_fake_bazel_build(whl_src: Path):
    def fake_bazel_build(
        *,
        bazel,
        workspace_root,
        target_label,
        bep_path,
        log_path,
        extra_bazel_args=(),
    ):
        del bazel, workspace_root, log_path, extra_bazel_args
        _write_bep(
            bep_path,
            [
                {
                    'id': {'namedSet': {'id': '0'}},
                    'namedSetOfFiles': {'files': [{'uri': whl_src.as_uri()}]},
                },
                {
                    'id': {'targetCompleted': {'label': target_label}},
                    'completed': {
                        'success': True,
                        'outputGroup': [
                            {'name': 'default', 'fileSets': [{'id': '0'}]}
                        ],
                    },
                },
            ],
        )

    return fake_bazel_build


class RunActionTest(unittest.TestCase):
    """Tests for run_action_impl and upstream wrapper."""

    def test_missing_env_raises(self) -> None:
        with self.assertRaises(ValueError):
            upstream_action.run_action(None)

    def test_upstream_populates_cache_and_hits_digest_fast_path(self) -> None:
        """Populates pip_cache via Bazel and caches based on lockfile digest."""
        with tempfile.TemporaryDirectory() as tmp:
            pw_root, env_root, lockfile = _setup_upstream_workspace(tmp)
            whl_src_dir = Path(tmp) / 'bazel_external'
            whl_src_dir.mkdir()
            whl_src = whl_src_dir / 'foo-1.0.0-py3-none-any.whl'
            whl_src.write_bytes(b'fake-wheel-content')

            env = _make_env(pw_root, env_root)
            with (
                mock.patch.dict(os.environ, {}, clear=False),
                mock.patch.object(
                    action, '_host_platform', return_value=('linux', 'x86_64')
                ),
                mock.patch.object(
                    action.shutil, 'which', return_value='/usr/bin/bazel'
                ),
                mock.patch.object(
                    action, '_detect_python_version', return_value='3.11'
                ),
                mock.patch.object(
                    action,
                    '_run_bazel_build',
                    side_effect=_make_fake_bazel_build(whl_src),
                ) as run_build,
            ):
                os.environ.pop('PW_ENVSETUP_FULL', None)
                os.environ.pop(action.DEFAULT_SKIP_ENV_VAR, None)

                upstream_action.run_action(env)
                self.assertEqual(run_build.call_count, 1)
                self.assertEqual(
                    run_build.call_args.kwargs['target_label'],
                    '//pw_env_setup/bazel/upstream_wheels:python_wheels_311',
                )
                pip_cache = env_root / 'pip_cache'
                self.assertEqual(env.get('PW_PIP_CACHE_DIR'), str(pip_cache))
                self.assertTrue((pip_cache / whl_src.name).is_file())

                # Second run with unchanged lockfile skips Bazel.
                upstream_action.run_action(env)
                self.assertEqual(run_build.call_count, 1)

                # Updating lockfile invalidates digest and re-runs Bazel.
                lockfile.write_text('foo==2.0.0\n', encoding='utf-8')
                upstream_action.run_action(env)
                self.assertEqual(run_build.call_count, 2)

                # PW_ENVSETUP_FULL bypasses cache even when lockfile matches.
                os.environ['PW_ENVSETUP_FULL'] = '1'
                upstream_action.run_action(env)
                self.assertEqual(run_build.call_count, 3)

    def test_downstream_uses_project_root_and_custom_config(self) -> None:
        """Downstream callers run Bazel in PW_PROJECT_ROOT with custom args."""
        with tempfile.TemporaryDirectory() as tmp:
            project_root = Path(tmp) / 'downstream_project'
            pw_root = project_root / 'third_party' / 'pigweed'
            env_root = project_root / 'environment'
            lockfile = project_root / 'tools' / 'requirements_darwin_lock.txt'
            lockfile.parent.mkdir(parents=True)
            lockfile.write_text('bar==2.0.0\n', encoding='utf-8')
            pw_root.mkdir(parents=True)
            env_root.mkdir(parents=True)

            whl_src_dir = Path(tmp) / 'bazel_external'
            whl_src_dir.mkdir()
            whl_src = whl_src_dir / 'bar-2.0.0-py3-none-any.whl'
            whl_src.write_bytes(b'downstream-wheel')

            env = _make_env(pw_root, env_root, project_root=project_root)
            with (
                mock.patch.dict(os.environ, {}, clear=False),
                mock.patch.object(
                    action, '_host_platform', return_value=('darwin', 'aarch64')
                ),
                mock.patch.object(
                    action.shutil, 'which', return_value='/usr/bin/bazel'
                ),
                mock.patch.object(
                    action, '_detect_python_version', return_value='3.12'
                ),
                mock.patch.object(
                    action,
                    '_run_bazel_build',
                    side_effect=_make_fake_bazel_build(whl_src),
                ) as run_build,
            ):
                os.environ.pop('PW_ENVSETUP_FULL', None)
                os.environ.pop(action.DEFAULT_SKIP_ENV_VAR, None)

                action.run_action_impl(
                    env=env,
                    lockfiles_by_platform={
                        ('darwin', 'arm64'): (
                            'tools/requirements_darwin_lock.txt'
                        ),
                    },
                    supported_python_versions=('3.12',),
                    bazel_target='//tools/python:wheels_{version_nodot}',
                    extra_bazel_args=('--config=airlock',),
                )

                self.assertEqual(run_build.call_count, 1)
                self.assertEqual(
                    run_build.call_args.kwargs['workspace_root'], project_root
                )
                self.assertEqual(
                    run_build.call_args.kwargs['target_label'],
                    '//tools/python:wheels_312',
                )
                self.assertEqual(
                    run_build.call_args.kwargs['extra_bazel_args'],
                    ('--config=airlock',),
                )
                self.assertTrue(
                    (env_root / 'pip_cache' / whl_src.name).is_file()
                )

    def test_skips_cleanly_when_disabled_or_unsupported(self) -> None:
        """Skips Bazel cleanly while still setting PW_PIP_CACHE_DIR."""
        with tempfile.TemporaryDirectory() as tmp:
            pw_root, env_root, _ = _setup_upstream_workspace(tmp)

            # Explicit opt-out via PW_SKIP_BAZEL_PIP_CACHE.
            env = _make_env(pw_root, env_root)
            with (
                mock.patch.dict(
                    os.environ,
                    {action.DEFAULT_SKIP_ENV_VAR: '1'},
                    clear=False,
                ),
                mock.patch.object(action, '_run_bazel_build') as run_build,
            ):
                upstream_action.run_action(env)
                run_build.assert_not_called()
            self.assertEqual(
                env.get('PW_PIP_CACHE_DIR'), str(env_root / 'pip_cache')
            )
            self.assertTrue((env_root / 'pip_cache').is_dir())

            # Unsupported host platform (Intel macOS).
            env2 = _make_env(pw_root, env_root)
            with (
                mock.patch.dict(os.environ, {}, clear=False),
                mock.patch.object(
                    action, '_host_platform', return_value=('darwin', 'x86_64')
                ),
                mock.patch.object(action, '_run_bazel_build') as run_build,
            ):
                os.environ.pop(action.DEFAULT_SKIP_ENV_VAR, None)
                upstream_action.run_action(env2)
                run_build.assert_not_called()
            self.assertEqual(
                env2.get('PW_PIP_CACHE_DIR'), str(env_root / 'pip_cache')
            )

            # Unsupported Python version.
            env3 = _make_env(pw_root, env_root)
            with (
                mock.patch.dict(os.environ, {}, clear=False),
                mock.patch.object(
                    action, '_host_platform', return_value=('linux', 'x86_64')
                ),
                mock.patch.object(
                    action.shutil, 'which', return_value='/usr/bin/bazel'
                ),
                mock.patch.object(
                    action, '_detect_python_version', return_value='3.10'
                ),
                mock.patch.object(action, '_run_bazel_build') as run_build,
            ):
                os.environ.pop(action.DEFAULT_SKIP_ENV_VAR, None)
                upstream_action.run_action(env3)
                run_build.assert_not_called()

    def test_run_bazel_build_raises_with_log_output_on_failure(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            log_path = Path(tmp) / 'logs' / 'bazel-pip-cache.log'
            bep_path = Path(tmp) / 'bep.json'

            def fake_call(_cmd, **kwargs):
                kwargs['stdout'].write('ERROR: build failed\n')
                return 1

            with (
                mock.patch.object(
                    action.platform, 'system', return_value='Linux'
                ),
                mock.patch.object(
                    action.subprocess, 'call', side_effect=fake_call
                ),
            ):
                with self.assertRaises(subprocess.CalledProcessError) as ctx:
                    action._run_bazel_build(
                        bazel='bazel',
                        workspace_root=Path(tmp),
                        target_label=(
                            '//pw_env_setup/bazel/upstream_wheels:'
                            'python_wheels_311'
                        ),
                        bep_path=bep_path,
                        log_path=log_path,
                    )
            self.assertIn('ERROR: build failed', ctx.exception.output)

    def test_run_bazel_build_shuts_down_on_windows_luci(self) -> None:
        """Windows LUCI runs `bazel shutdown` on both pass and failure."""
        with tempfile.TemporaryDirectory() as tmp:
            log_path = Path(tmp) / 'logs' / 'bazel-pip-cache.log'
            bep_path = Path(tmp) / 'bep.json'
            calls: list[list[str]] = []

            def fake_call(cmd, **_kwargs):
                calls.append(list(cmd))
                return 0

            with (
                mock.patch.object(
                    action.platform, 'system', return_value='Windows'
                ),
                mock.patch.dict(
                    os.environ, {'LUCI_CONTEXT': '/tmp/luci'}, clear=False
                ),
                mock.patch.object(
                    action.subprocess, 'call', side_effect=fake_call
                ),
            ):
                action._run_bazel_build(
                    bazel='bazel.EXE',
                    workspace_root=Path(tmp),
                    target_label='//pkg:wheels_311',
                    bep_path=bep_path,
                    log_path=log_path,
                )

            self.assertEqual(len(calls), 2)
            self.assertEqual(calls[0][:2], ['bazel.EXE', 'build'])
            self.assertEqual(calls[1], ['bazel.EXE', 'shutdown'])

            # Also shuts down when `bazel build` fails.
            calls.clear()

            def fake_failing_call(cmd, **_kwargs):
                calls.append(list(cmd))
                return 1 if cmd[1] == 'build' else 0

            with (
                mock.patch.object(
                    action.platform, 'system', return_value='Windows'
                ),
                mock.patch.dict(
                    os.environ, {'SWARMING_BOT_ID': 'win-bot-1'}, clear=False
                ),
                mock.patch.object(
                    action.subprocess, 'call', side_effect=fake_failing_call
                ),
            ):
                with self.assertRaises(subprocess.CalledProcessError):
                    action._run_bazel_build(
                        bazel='bazel.EXE',
                        workspace_root=Path(tmp),
                        target_label='//pkg:wheels_311',
                        bep_path=bep_path,
                        log_path=log_path,
                    )

            self.assertEqual(len(calls), 2)
            self.assertEqual(calls[1], ['bazel.EXE', 'shutdown'])

    def test_run_bazel_build_skips_shutdown_locally_and_on_non_windows(
        self,
    ) -> None:
        """Local Windows workstations and non-Windows LUCI keep server warm."""
        with tempfile.TemporaryDirectory() as tmp:
            log_path = Path(tmp) / 'logs' / 'bazel-pip-cache.log'
            bep_path = Path(tmp) / 'bep.json'
            calls: list[list[str]] = []

            def fake_call(cmd, **_kwargs):
                calls.append(list(cmd))
                return 0

            # Local Windows workstation (no LUCI_CONTEXT or SWARMING_BOT_ID).
            with (
                mock.patch.object(
                    action.platform, 'system', return_value='Windows'
                ),
                mock.patch.dict(os.environ, {}, clear=False),
                mock.patch.object(
                    action.subprocess, 'call', side_effect=fake_call
                ),
            ):
                os.environ.pop('LUCI_CONTEXT', None)
                os.environ.pop('SWARMING_BOT_ID', None)
                action._run_bazel_build(
                    bazel='bazel.EXE',
                    workspace_root=Path(tmp),
                    target_label='//pkg:wheels_311',
                    bep_path=bep_path,
                    log_path=log_path,
                )
            self.assertEqual(len(calls), 1)
            self.assertEqual(calls[0][:2], ['bazel.EXE', 'build'])

            # Linux LUCI bot.
            calls.clear()
            with (
                mock.patch.object(
                    action.platform, 'system', return_value='Linux'
                ),
                mock.patch.dict(
                    os.environ,
                    {'LUCI_CONTEXT': '/tmp/luci', 'SWARMING_BOT_ID': 'lin-1'},
                    clear=False,
                ),
                mock.patch.object(
                    action.subprocess, 'call', side_effect=fake_call
                ),
            ):
                action._run_bazel_build(
                    bazel='bazel',
                    workspace_root=Path(tmp),
                    target_label='//pkg:wheels_311',
                    bep_path=bep_path,
                    log_path=log_path,
                )
            self.assertEqual(len(calls), 1)
            self.assertEqual(calls[0][:2], ['bazel', 'build'])


class GNIVisitorPipCacheTest(unittest.TestCase):
    """Tests for PW_PIP_CACHE_DIR serialization in GNIVisitor."""

    def test_serializes_pw_pip_cache_dir(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            project_root = Path(tmp)
            env_dir = project_root / 'environment'
            gni_file = env_dir / 'build_overrides' / 'pigweed_environment.gni'
            pip_cache = env_dir / 'pip_cache'

            env = environment.Environment()
            env.set('PW_PIP_CACHE_DIR', str(pip_cache))

            buf = io.StringIO()
            visitor = gni_visitor.GNIVisitor(str(project_root), str(gni_file))
            visitor.serialize(env, buf)

            expected = (
                'pw_env_setup_PIP_CACHE_DIR = '
                'get_path_info("../pip_cache", "abspath")'
            )
            self.assertIn(expected, buf.getvalue())


if __name__ == '__main__':
    unittest.main()
