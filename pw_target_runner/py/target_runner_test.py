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
"""Unit tests for pw_target_runner Python helpers."""

from __future__ import annotations

import logging
import os
from pathlib import Path
import shlex
import signal
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock

from pw_target_runner import _runfiles, client, server


def _write_fake_server_script(tmp_dir: Path, python_body: str) -> str:
    """Writes an executable POSIX wrapper around a Python stub script."""
    py_script = tmp_dir / 'fake_server.py'
    py_script.write_text(python_body, encoding='utf-8')
    sh_script = tmp_dir / 'fake_server.sh'
    sh_script.write_text(
        '#!/bin/sh\n'
        f'exec {shlex.quote(sys.executable)} {shlex.quote(str(py_script))} '
        '"$@"\n',
        encoding='utf-8',
    )
    sh_script.chmod(0o755)
    return str(sh_script)


def _wait_for_file(path: Path, timeout_s: float = 5.0) -> bool:
    """Polls until `path` exists or `timeout_s` elapses."""
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if path.is_file():
            return True
        time.sleep(0.01)
    return False


class TextProtoConfigTest(unittest.TestCase):
    """Tests text-proto ServerConfig generation helpers."""

    def test_generate_runner_escapes_textproto_characters(self) -> None:
        block = server.generate_runner(
            r'C:\tools\runner.exe',
            [
                '--port',
                'COM3',
                '--flag="quoted"',
                'line1\nline2\r\t\x00',
            ],
        )
        self.assertIn('command: "C:\\\\tools\\\\runner.exe"', block)
        self.assertIn('args: "--port"', block)
        self.assertIn('args: "COM3"', block)
        self.assertIn('args: "--flag=\\"quoted\\""', block)
        self.assertIn('args: "line1\\nline2\\r\\t\\000"', block)

    def test_generate_runner_rejects_empty_command(self) -> None:
        with self.assertRaises(ValueError):
            server.generate_runner('', ['--port', '/dev/ttyACM0'])

    def test_generate_server_config_joins_entries(self) -> None:
        cfg = server.generate_server_config(
            [
                server.RunnerEntry(
                    command='/bin/runner', args=('--port', '/dev/ttyACM0')
                ),
                server.RunnerEntry(
                    command='/bin/runner', args=('--port', '/dev/ttyACM1')
                ),
            ]
        )
        self.assertEqual(cfg.count('runner {'), 2)
        self.assertIn('args: "/dev/ttyACM0"', cfg)
        self.assertIn('args: "/dev/ttyACM1"', cfg)


class RunfileResolutionTest(unittest.TestCase):
    """Tests Bazel runfile and PATH fallback command resolution."""

    def test_resolve_client_command_with_bazel_runfiles(self) -> None:
        if _runfiles.runfiles is None:
            self.skipTest('python.runfiles not available outside Bazel')
        client_cmd = client.resolve_client_command()
        self.assertNotEqual(client_cmd, client.DEFAULT_CLIENT_COMMAND)
        self.assertTrue(Path(client_cmd).is_file())

    def test_resolve_server_command_with_bazel_runfiles(self) -> None:
        if _runfiles.runfiles is None:
            self.skipTest('python.runfiles not available outside Bazel')
        server_cmd = server.resolve_server_command()
        self.assertNotEqual(server_cmd, server.DEFAULT_SERVER_COMMAND)
        self.assertTrue(Path(server_cmd).is_file())

    def test_resolve_client_command_falls_back_when_runfiles_unavailable(
        self,
    ) -> None:
        with mock.patch.object(_runfiles, 'runfiles', None):
            self.assertEqual(
                client.resolve_client_command(),
                client.DEFAULT_CLIENT_COMMAND,
            )

    def test_resolve_server_command_falls_back_when_runfiles_unavailable(
        self,
    ) -> None:
        with mock.patch.object(_runfiles, 'runfiles', None):
            self.assertEqual(
                server.resolve_server_command(),
                server.DEFAULT_SERVER_COMMAND,
            )

    def test_resolve_command_falls_back_when_runfile_module_missing(
        self,
    ) -> None:
        fake_runfiles = mock.Mock()
        with (
            mock.patch.object(_runfiles, 'runfiles', fake_runfiles),
            mock.patch.object(
                _runfiles.importlib,
                'import_module',
                side_effect=ImportError('missing'),
            ),
        ):
            self.assertEqual(
                client.resolve_client_command(),
                client.DEFAULT_CLIENT_COMMAND,
            )

    def test_resolve_command_falls_back_when_runfiles_create_returns_none(
        self,
    ) -> None:
        fake_runfiles = mock.Mock()
        fake_runfiles.Create.return_value = None
        fake_mod = mock.Mock(RLOCATION=('repo/bin', ''))
        with (
            mock.patch.object(_runfiles, 'runfiles', fake_runfiles),
            mock.patch.object(
                _runfiles.importlib, 'import_module', return_value=fake_mod
            ),
        ):
            self.assertEqual(
                server.resolve_server_command(),
                server.DEFAULT_SERVER_COMMAND,
            )

    def test_resolve_client_command_raises_when_bazel_runfile_missing(
        self,
    ) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fake_rf = mock.Mock()
            fake_rf.Rlocation.return_value = str(Path(tmp) / 'missing_client')
            fake_runfiles = mock.Mock()
            fake_runfiles.Create.return_value = fake_rf
            fake_mod = mock.Mock(RLOCATION=('repo/client', ''))

            with (
                mock.patch.object(_runfiles, 'runfiles', fake_runfiles),
                mock.patch.object(
                    _runfiles.importlib,
                    'import_module',
                    return_value=fake_mod,
                ),
            ):
                with self.assertRaises(FileNotFoundError):
                    client.resolve_client_command()

    def test_resolve_server_command_raises_when_bazel_runfile_missing(
        self,
    ) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fake_rf = mock.Mock()
            fake_rf.Rlocation.return_value = str(Path(tmp) / 'missing_server')
            fake_runfiles = mock.Mock()
            fake_runfiles.Create.return_value = fake_rf
            fake_mod = mock.Mock(RLOCATION=('repo/server', ''))

            with (
                mock.patch.object(_runfiles, 'runfiles', fake_runfiles),
                mock.patch.object(
                    _runfiles.importlib,
                    'import_module',
                    return_value=fake_mod,
                ),
            ):
                with self.assertRaises(FileNotFoundError):
                    server.resolve_server_command()


class ClientHelpersTest(unittest.TestCase):
    """Tests pw_target_runner.client argument parsing and launching."""

    def test_launch_client_with_bazel_binary_passes_server_suggestion(
        self,
    ) -> None:
        with (
            mock.patch.object(
                client,
                'resolve_client_command',
                return_value='/runfiles/client',
            ),
            mock.patch.object(
                client.subprocess,
                'run',
                return_value=mock.Mock(returncode=0),
            ) as run_mock,
        ):
            rc = client.launch_client(
                binary=Path('test.elf'),
                server_port=12345,
                server_suggestion='bazelisk run //target:server',
                runner_args=('--chip', 'MSPM0G3507'),
            )
            self.assertEqual(rc, 0)
            run_mock.assert_called_once_with(
                [
                    '/runfiles/client',
                    '-binary',
                    'test.elf',
                    '-port',
                    '12345',
                    '-runner_arg',
                    '--chip',
                    '-runner_arg',
                    'MSPM0G3507',
                    '-server_suggestion',
                    'bazelisk run //target:server',
                ],
                check=False,
            )

    def test_launch_client_with_fallback_omits_server_suggestion(self) -> None:
        with (
            mock.patch.object(
                client,
                'resolve_client_command',
                return_value=client.DEFAULT_CLIENT_COMMAND,
            ),
            mock.patch.object(
                client.subprocess,
                'run',
                return_value=mock.Mock(returncode=0),
            ) as run_mock,
        ):
            rc = client.launch_client(
                binary='test.elf',
                server_port=12345,
                server_suggestion='bazelisk run //target:server',
            )
            self.assertEqual(rc, 0)
            run_mock.assert_called_once_with(
                [
                    client.DEFAULT_CLIENT_COMMAND,
                    '-binary',
                    'test.elf',
                    '-port',
                    '12345',
                ],
                check=False,
            )

    def test_create_argument_parser_defaults_and_overrides(self) -> None:
        parser = client.create_argument_parser(
            default_port=34172,
            description='Custom client',
        )
        self.assertEqual(parser.description, 'Custom client')

        default_args = parser.parse_args(['out/test.elf'])
        self.assertEqual(default_args.binary, Path('out/test.elf'))
        self.assertEqual(default_args.server_port, 34172)

        override_args = parser.parse_args(
            ['--server-port', '9000', 'out/other.elf']
        )
        self.assertEqual(override_args.binary, Path('out/other.elf'))
        self.assertEqual(override_args.server_port, 9000)

    def test_main_forwards_parsed_args_to_launch_client(self) -> None:
        with mock.patch.object(
            client, 'launch_client', return_value=7
        ) as launch_mock:
            rc = client.main(
                default_port=34172,
                server_suggestion='bazelisk run //target:server',
                argv=['--server-port', '4444', 'app.elf'],
            )
        self.assertEqual(rc, 7)
        launch_mock.assert_called_once_with(
            binary=Path('app.elf'),
            server_port=4444,
            server_suggestion='bazelisk run //target:server',
        )


class ServerHelpersTest(unittest.TestCase):
    """Tests pw_target_runner.server argument parsing and launching."""

    def test_create_argument_parser_defaults_and_overrides(self) -> None:
        parser = server.create_argument_parser(
            default_port=34172,
            description='Custom server',
        )
        self.assertEqual(parser.description, 'Custom server')

        default_args = parser.parse_args([])
        self.assertEqual(default_args.server_port, 34172)
        self.assertIsNone(default_args.server_config)
        self.assertFalse(default_args.verbose)

        override_args = parser.parse_args(
            ['--server-port', '9999', '--server-config', 'cfg.txt', '-v']
        )
        self.assertEqual(override_args.server_port, 9999)
        self.assertEqual(override_args.server_config, Path('cfg.txt'))
        self.assertTrue(override_args.verbose)

    def test_launch_server_requires_config_or_writer(self) -> None:
        with self.assertRaises(ValueError):
            server.launch_server(server_config=None, server_port=1234)

    def test_launch_server_explicit_config(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            cfg = Path(tmp) / 'explicit.cfg'
            cfg.write_text('runner { command: "echo" }\n', encoding='utf-8')
            writer_mock = mock.Mock()
            fake_proc = mock.MagicMock()
            fake_proc.__enter__.return_value = fake_proc
            fake_proc.wait.return_value = 0
            fake_proc.poll.return_value = 0
            with (
                mock.patch.object(
                    server,
                    'resolve_server_command',
                    return_value='/runfiles/server',
                ),
                mock.patch.object(
                    server.subprocess, 'Popen', return_value=fake_proc
                ) as popen_mock,
            ):
                rc = server.launch_server(
                    server_config=cfg,
                    server_port=9999,
                    write_config=writer_mock,
                )
                self.assertEqual(rc, 0)
                popen_mock.assert_called_once_with(
                    ['/runfiles/server', '-config', str(cfg), '-port', '9999']
                )
            writer_mock.assert_not_called()
            self.assertTrue(cfg.exists())

    def test_launch_server_omits_port_when_none(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            cfg = Path(tmp) / 'explicit.cfg'
            cfg.write_text('runner { command: "echo" }\n', encoding='utf-8')
            fake_proc = mock.MagicMock()
            fake_proc.__enter__.return_value = fake_proc
            fake_proc.wait.return_value = 0
            fake_proc.poll.return_value = 0
            with (
                mock.patch.object(
                    server,
                    'resolve_server_command',
                    return_value='/runfiles/server',
                ),
                mock.patch.object(
                    server.subprocess, 'Popen', return_value=fake_proc
                ) as popen_mock,
            ):
                rc = server.launch_server(server_config=cfg, server_port=None)
                self.assertEqual(rc, 0)
                popen_mock.assert_called_once_with(
                    ['/runfiles/server', '-config', str(cfg)]
                )

    def test_launch_server_cleans_up_temp_config_on_exit(self) -> None:
        """Verifies temporary server config is removed after server exit."""
        created_paths: list[Path] = []

        def fake_writer(path: Path) -> None:
            created_paths.append(path)
            path.write_text('runner { command: "ok" }\n', encoding='utf-8')

        fake_proc = mock.MagicMock()
        fake_proc.__enter__.return_value = fake_proc
        fake_proc.poll.return_value = 0

        def fake_wait(timeout: float | None = None) -> int:
            del timeout
            self.assertEqual(len(created_paths), 1)
            self.assertTrue(created_paths[0].is_file())
            return 0

        fake_proc.wait.side_effect = fake_wait

        with (
            mock.patch.object(
                server, 'resolve_server_command', return_value='/bin/server'
            ),
            mock.patch.object(
                server.subprocess, 'Popen', return_value=fake_proc
            ),
        ):
            rc = server.launch_server(
                server_config=None,
                server_port=8080,
                write_config=fake_writer,
            )
        self.assertEqual(rc, 0)
        self.assertEqual(len(created_paths), 1)
        self.assertFalse(created_paths[0].exists())

    def test_launch_server_cleans_up_temp_config_when_writer_fails(
        self,
    ) -> None:
        created_paths: list[Path] = []

        def failing_writer(path: Path) -> None:
            created_paths.append(path)
            raise RuntimeError('no boards detected')

        with mock.patch.object(
            server, 'resolve_server_command', return_value='/bin/server'
        ):
            with self.assertRaisesRegex(RuntimeError, 'no boards detected'):
                server.launch_server(
                    server_config=None,
                    server_port=8080,
                    write_config=failing_writer,
                )
        self.assertEqual(len(created_paths), 1)
        self.assertFalse(created_paths[0].exists())

    def test_launch_server_terminates_child_and_cleans_up_on_sigterm(
        self,
    ) -> None:
        """Verifies SIGTERM terminates the child, cleans up, and returns 0."""
        if os.name != 'posix' or not hasattr(signal, 'SIGTERM'):
            self.skipTest('POSIX SIGTERM not available on this platform')

        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            ready_file = tmp_dir / 'ready.pid'
            ready_tmp = tmp_dir / 'ready.pid.tmp'
            fake_server = _write_fake_server_script(
                tmp_dir,
                f"""import os, time
with open({str(ready_tmp)!r}, 'w', encoding='utf-8') as f:
    f.write(str(os.getpid()))
os.replace({str(ready_tmp)!r}, {str(ready_file)!r})
time.sleep(60)
""",
            )

            created_paths: list[Path] = []
            thread_errors: list[str] = []

            def fake_writer(path: Path) -> None:
                created_paths.append(path)
                path.write_text('runner { command: "ok" }\n', encoding='utf-8')

            def send_sigterm_when_ready() -> None:
                if not _wait_for_file(ready_file):
                    thread_errors.append('child process did not become ready')
                    return
                os.kill(os.getpid(), signal.SIGTERM)

            orig_handler = signal.getsignal(signal.SIGTERM)
            sender = threading.Thread(target=send_sigterm_when_ready)
            sender.start()
            try:
                with mock.patch.object(
                    server, 'resolve_server_command', return_value=fake_server
                ):
                    rc = server.launch_server(
                        server_config=None,
                        server_port=8080,
                        write_config=fake_writer,
                    )
            finally:
                sender.join(timeout=5.0)

            self.assertEqual(thread_errors, [])
            self.assertEqual(rc, 0)
            self.assertEqual(len(created_paths), 1)
            self.assertFalse(created_paths[0].exists())
            child_pid = int(ready_file.read_text(encoding='utf-8').strip())
            with self.assertRaises(ProcessLookupError):
                os.kill(child_pid, 0)
            self.assertEqual(signal.getsignal(signal.SIGTERM), orig_handler)

    def test_launch_server_kills_unresponsive_child_after_timeout(
        self,
    ) -> None:
        """Verifies SIGKILL fallback when the child ignores SIGTERM."""
        if os.name != 'posix' or not hasattr(signal, 'SIGTERM'):
            self.skipTest('POSIX SIGTERM not available on this platform')

        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            ready_file = tmp_dir / 'ready.pid'
            ready_tmp = tmp_dir / 'ready.pid.tmp'
            fake_server = _write_fake_server_script(
                tmp_dir,
                f"""import os, signal, time
signal.signal(signal.SIGTERM, signal.SIG_IGN)
with open({str(ready_tmp)!r}, 'w', encoding='utf-8') as f:
    f.write(str(os.getpid()))
os.replace({str(ready_tmp)!r}, {str(ready_file)!r})
time.sleep(60)
""",
            )

            created_paths: list[Path] = []
            thread_errors: list[str] = []

            def fake_writer(path: Path) -> None:
                created_paths.append(path)
                path.write_text('runner { command: "ok" }\n', encoding='utf-8')

            def send_sigterm_when_ready() -> None:
                if not _wait_for_file(ready_file):
                    thread_errors.append('child process did not become ready')
                    return
                os.kill(os.getpid(), signal.SIGTERM)

            sender = threading.Thread(target=send_sigterm_when_ready)
            sender.start()
            try:
                with (
                    mock.patch.object(
                        server,
                        'resolve_server_command',
                        return_value=fake_server,
                    ),
                    mock.patch.object(
                        server, '_CHILD_TERMINATE_TIMEOUT_S', 0.1
                    ),
                ):
                    rc = server.launch_server(
                        server_config=None,
                        server_port=8080,
                        write_config=fake_writer,
                    )
            finally:
                sender.join(timeout=5.0)

            self.assertEqual(thread_errors, [])
            self.assertEqual(rc, 0)
            self.assertEqual(len(created_paths), 1)
            self.assertFalse(created_paths[0].exists())
            child_pid = int(ready_file.read_text(encoding='utf-8').strip())
            with self.assertRaises(ProcessLookupError):
                os.kill(child_pid, 0)

    def test_launch_server_from_worker_thread_skips_sigterm_handler(
        self,
    ) -> None:
        """Verifies launch_server() does not call signal.signal() off main."""
        created_paths: list[Path] = []
        result: list[int] = []
        errors: list[BaseException] = []

        def fake_writer(path: Path) -> None:
            created_paths.append(path)
            path.write_text('runner { command: "ok" }\n', encoding='utf-8')

        fake_proc = mock.MagicMock()
        fake_proc.__enter__.return_value = fake_proc
        fake_proc.wait.return_value = 0
        fake_proc.poll.return_value = 0

        def run_in_thread() -> None:
            try:
                result.append(
                    server.launch_server(
                        server_config=None,
                        server_port=8080,
                        write_config=fake_writer,
                    )
                )
            except Exception as exc:  # pylint: disable=broad-exception-caught
                errors.append(exc)

        with (
            mock.patch.object(
                server, 'resolve_server_command', return_value='/bin/server'
            ),
            mock.patch.object(
                server.subprocess, 'Popen', return_value=fake_proc
            ),
            mock.patch.object(
                server.signal, 'signal', wraps=signal.signal
            ) as signal_mock,
        ):
            worker = threading.Thread(target=run_in_thread)
            worker.start()
            worker.join(timeout=5.0)

        self.assertFalse(worker.is_alive())
        self.assertEqual(errors, [])
        self.assertEqual(result, [0])
        signal_mock.assert_not_called()
        self.assertEqual(len(created_paths), 1)
        self.assertFalse(created_paths[0].exists())

    def test_launch_server_kills_child_on_keyboard_interrupt_in_terminate(
        self,
    ) -> None:
        """Verifies Ctrl-C during terminate() still escalates to kill()."""
        created_paths: list[Path] = []

        def fake_writer(path: Path) -> None:
            created_paths.append(path)
            path.write_text('runner { command: "ok" }\n', encoding='utf-8')

        fake_proc = mock.MagicMock()
        fake_proc.__enter__.return_value = fake_proc
        fake_proc.poll.return_value = None
        fake_proc.wait.side_effect = [KeyboardInterrupt(), -9]
        fake_proc.terminate.side_effect = KeyboardInterrupt()

        orig_handler = (
            signal.getsignal(signal.SIGTERM)
            if hasattr(signal, 'SIGTERM')
            else None
        )
        with (
            mock.patch.object(
                server, 'resolve_server_command', return_value='/bin/server'
            ),
            mock.patch.object(
                server.subprocess, 'Popen', return_value=fake_proc
            ),
        ):
            with self.assertRaises(KeyboardInterrupt):
                server.launch_server(
                    server_config=None,
                    server_port=8080,
                    write_config=fake_writer,
                )

        fake_proc.terminate.assert_called_once()
        fake_proc.kill.assert_called_once()
        self.assertEqual(fake_proc.wait.call_count, 2)
        self.assertEqual(len(created_paths), 1)
        self.assertFalse(created_paths[0].exists())
        if orig_handler is not None:
            self.assertEqual(signal.getsignal(signal.SIGTERM), orig_handler)

    def test_launch_server_ignores_late_sigterm_during_cleanup(self) -> None:
        """Verifies a late SIGTERM during cleanup does not raise or leak."""
        if os.name != 'posix' or not hasattr(signal, 'SIGTERM'):
            self.skipTest('POSIX SIGTERM not available on this platform')

        created_paths: list[Path] = []

        def fake_writer(path: Path) -> None:
            created_paths.append(path)
            path.write_text('runner { command: "ok" }\n', encoding='utf-8')

        fake_proc = mock.MagicMock()
        fake_proc.__enter__.return_value = fake_proc
        fake_proc.poll.return_value = 0

        def trigger_first_sigterm(timeout: float | None = None) -> int:
            del timeout
            os.kill(os.getpid(), signal.SIGTERM)
            raise server.subprocess.TimeoutExpired(
                cmd=['/bin/server'], timeout=0.1
            )

        fake_proc.wait.side_effect = trigger_first_sigterm

        def send_late_sigterm(*_args: object, **_kwargs: object) -> None:
            os.kill(os.getpid(), signal.SIGTERM)

        orig_handler = signal.getsignal(signal.SIGTERM)
        with (
            mock.patch.object(
                server, 'resolve_server_command', return_value='/bin/server'
            ),
            mock.patch.object(
                server.subprocess, 'Popen', return_value=fake_proc
            ),
            mock.patch.object(
                logging.getLogger(server.__name__),
                'info',
                side_effect=send_late_sigterm,
            ) as log_mock,
        ):
            rc = server.launch_server(
                server_config=None,
                server_port=8080,
                write_config=fake_writer,
            )

        self.assertEqual(rc, 0)
        log_mock.assert_called_once()
        self.assertEqual(len(created_paths), 1)
        self.assertFalse(created_paths[0].exists())
        self.assertEqual(signal.getsignal(signal.SIGTERM), orig_handler)

    def test_launch_server_restores_sigterm_handler_when_unlink_fails(
        self,
    ) -> None:
        """Verifies handler restoration runs even if temp unlink() fails."""
        if not hasattr(signal, 'SIGTERM'):
            self.skipTest('SIGTERM not available on this platform')

        created_paths: list[Path] = []
        real_unlink = Path.unlink

        def fake_writer(path: Path) -> None:
            created_paths.append(path)
            path.write_text('runner { command: "ok" }\n', encoding='utf-8')

        def failing_unlink(path: Path, missing_ok: bool = False) -> None:
            if created_paths and path == created_paths[0]:
                raise PermissionError('file in use')
            real_unlink(path, missing_ok=missing_ok)

        fake_proc = mock.MagicMock()
        fake_proc.__enter__.return_value = fake_proc
        fake_proc.wait.return_value = 0
        fake_proc.poll.return_value = 0

        orig_handler = signal.getsignal(signal.SIGTERM)
        try:
            with (
                mock.patch.object(
                    server,
                    'resolve_server_command',
                    return_value='/bin/server',
                ),
                mock.patch.object(
                    server.subprocess, 'Popen', return_value=fake_proc
                ),
                mock.patch.object(Path, 'unlink', new=failing_unlink),
            ):
                with self.assertRaises(PermissionError):
                    server.launch_server(
                        server_config=None,
                        server_port=8080,
                        write_config=fake_writer,
                    )
            self.assertEqual(signal.getsignal(signal.SIGTERM), orig_handler)
        finally:
            for path in created_paths:
                real_unlink(path, missing_ok=True)

    def test_launch_server_stops_before_spawning_on_sigterm_in_write_config(
        self,
    ) -> None:
        """Verifies SIGTERM during write_config skips spawning and cleans up."""
        if os.name != 'posix' or not hasattr(signal, 'SIGTERM'):
            self.skipTest('POSIX SIGTERM not available on this platform')

        created_paths: list[Path] = []

        def sigterm_writer(path: Path) -> None:
            created_paths.append(path)
            path.write_text('runner { command: "ok" }\n', encoding='utf-8')
            os.kill(os.getpid(), signal.SIGTERM)

        orig_handler = signal.getsignal(signal.SIGTERM)
        with (
            mock.patch.object(
                server, 'resolve_server_command', return_value='/bin/server'
            ),
            mock.patch.object(server.subprocess, 'Popen') as popen_mock,
        ):
            rc = server.launch_server(
                server_config=None,
                server_port=8080,
                write_config=sigterm_writer,
            )

        self.assertEqual(rc, 0)
        popen_mock.assert_not_called()
        self.assertEqual(len(created_paths), 1)
        self.assertFalse(created_paths[0].exists())
        self.assertEqual(signal.getsignal(signal.SIGTERM), orig_handler)

    def test_main_configures_logging_and_forwards_args(self) -> None:
        writer = mock.Mock()
        with (
            mock.patch.object(server.pw_cli.log, 'install') as log_mock,
            mock.patch.object(
                server, 'launch_server', return_value=0
            ) as launch_mock,
        ):
            rc = server.main(
                default_port=34172,
                write_config=writer,
                argv=[
                    '--server-port',
                    '7777',
                    '--server-config',
                    's.cfg',
                    '-v',
                ],
            )
        self.assertEqual(rc, 0)
        log_mock.assert_called_once_with(level=logging.DEBUG)
        launch_mock.assert_called_once_with(
            server_config=Path('s.cfg'),
            server_port=7777,
            write_config=writer,
        )

    def test_main_returns_zero_on_keyboard_interrupt(self) -> None:
        with (
            mock.patch.object(server.pw_cli.log, 'install') as log_mock,
            mock.patch.object(
                server, 'launch_server', side_effect=KeyboardInterrupt
            ),
        ):
            rc = server.main(
                default_port=34172,
                write_config=mock.Mock(),
                argv=[],
            )
        self.assertEqual(rc, 0)
        log_mock.assert_called_once_with(level=logging.INFO)


if __name__ == '__main__':
    unittest.main()
