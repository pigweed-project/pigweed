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
"""Server helpers for configuring and launching pw_target_runner_server."""

from __future__ import annotations

import argparse
from collections.abc import Callable, Sequence
import contextlib
from dataclasses import dataclass
import logging
from pathlib import Path
import signal
import subprocess
import tempfile
import threading
from types import FrameType

import pw_cli.log

from pw_target_runner import _runfiles

_LOG = logging.getLogger(__name__)

#: Fallback server executable name resolved via ``PATH`` outside Bazel.
DEFAULT_SERVER_COMMAND = 'pw_target_runner_server'
_SERVER_RUNFILE_MODULE = 'pw_target_runner.server_runfile'
# Grace period after sending SIGTERM to let the Go server close its listener
# cleanly before escalating to SIGKILL.
_CHILD_TERMINATE_TIMEOUT_S = 5.0
# Poll interval while waiting on the child process so SIGTERM sets the flag
# without raising an asynchronous exception from the signal handler.
_WAIT_POLL_INTERVAL_S = 0.1


@dataclass(frozen=True)
class RunnerEntry:
    """Single worker runner configuration for ``pw_target_runner_server``."""

    #: Executable command invoked for each test request.
    command: str
    #: Additional option arguments prepended before the test binary path.
    args: tuple[str, ...] = ()


def escape_textproto(value: str) -> str:
    """Escapes a string value for protobuf text format.

    Args:
        value: Raw string value to embed inside a double-quoted textproto
            string literal.

    Returns:
        Escaped string safe for Go ``prototext`` parsing.
    """
    return (
        value.replace('\\', '\\\\')
        .replace('"', '\\"')
        .replace('\n', '\\n')
        .replace('\r', '\\r')
        .replace('\t', '\\t')
        .replace('\x00', '\\000')
    )


def generate_runner(command: str, arguments: Sequence[str]) -> str:
    """Generates a text-proto runner block for ``pw_target_runner_server``.

    Args:
        command: Non-empty executable path or command name for the worker.
        arguments: Option arguments passed to ``command`` before the test
            binary path.

    Returns:
        Text-format ``runner { ... }`` block terminated by a newline.

    Raises:
        ValueError: If ``command`` is empty.
    """
    if not command:
        raise ValueError('Runner command must not be empty')
    escaped_cmd = escape_textproto(command)
    lines = ['runner {', f'  command: "{escaped_cmd}"']
    for arg in arguments:
        lines.append(f'  args: "{escape_textproto(arg)}"')
    lines.append('}\n')
    return '\n'.join(lines)


def generate_server_config(runners: Sequence[RunnerEntry]) -> str:
    """Generates a complete text-proto ``ServerConfig`` for ``runners``.

    Args:
        runners: Worker configurations to serialize.

    Returns:
        Concatenated protobuf text-format ``ServerConfig`` string.

    Raises:
        ValueError: If any runner entry has an empty ``command``.
    """
    return ''.join(generate_runner(r.command, r.args) for r in runners)


def resolve_server_command() -> str:
    """Returns the Bazel runfiles server binary path or the ``PATH`` fallback.

    Returns:
        Path to the Bazel-built ``pw_target_runner_server`` binary when running
        under Bazel, or :data:`DEFAULT_SERVER_COMMAND` outside Bazel.

    Raises:
        FileNotFoundError: If running inside Bazel with the generated
            ``pw_target_runner.server_runfile`` module present, but the binary
            cannot be found on disk.
    """
    return _runfiles.resolve_runfile_command(
        _SERVER_RUNFILE_MODULE,
        DEFAULT_SERVER_COMMAND,
    )


def create_argument_parser(
    default_port: int,
    description: str | None = None,
) -> argparse.ArgumentParser:
    """Creates an argument parser for a ``pw_target_runner`` server CLI.

    Args:
        default_port: Default TCP port for ``--server-port``.
        description: Optional CLI description; defaults to this module's
            docstring.

    Returns:
        Configured ``ArgumentParser`` supporting ``--server-port``,
        ``--server-config``, and ``--verbose`` / ``-v``.
    """
    parser = argparse.ArgumentParser(description=description or __doc__)
    parser.add_argument(
        '--server-port',
        type=int,
        default=default_port,
        help='Port to launch the pw_target_runner server on',
    )
    parser.add_argument(
        '--server-config',
        type=Path,
        default=None,
        help='Optional explicit server config file',
    )
    parser.add_argument(
        '--verbose',
        '-v',
        action='store_true',
        help='Enable debug logging',
    )
    return parser


def _terminate_child(proc: subprocess.Popen[bytes]) -> None:
    """Terminates ``proc``, escalating to ``kill()`` on timeout or Ctrl-C."""
    try:
        if proc.poll() is not None:
            return
        try:
            proc.terminate()
        except OSError:
            # On Windows, TerminateProcess raises PermissionError if the child
            # exited between poll() and terminate().
            if proc.poll() is not None:
                return
            raise
        proc.wait(timeout=_CHILD_TERMINATE_TIMEOUT_S)
    except (subprocess.TimeoutExpired, KeyboardInterrupt):
        try:
            proc.kill()
        except OSError:
            if proc.poll() is not None:
                return
            raise
        proc.wait()


def launch_server(
    server_config: Path | None,
    server_port: int | None,
    write_config: Callable[[Path], None] | None = None,
) -> int:
    """Launches ``pw_target_runner_server`` with explicit or generated config.

    When ``server_config`` is provided, it takes precedence over
    ``write_config`` and is not modified or deleted on exit. Otherwise, a
    temporary configuration file is created, populated via ``write_config``,
    and removed on exit (including when ``write_config`` raises or ``SIGTERM``
    is received).

    Installs a temporary ``SIGTERM`` handler (when supported on the main
    thread) so cleanup terminates the child server process, removes any
    temporary configuration file, restores the prior handler, and returns ``0``
    cleanly.

    Args:
        server_config: Explicit path to a text-proto ``ServerConfig`` file, or
            ``None`` to generate a temporary file via ``write_config``.
        server_port: TCP port passed via ``-port``, or ``None`` to use the
            server binary's default port.
        write_config: Callback receiving the temporary config ``Path`` to
            populate when ``server_config`` is ``None``.

    Returns:
        Exit code returned by ``pw_target_runner_server``, or ``0`` on clean
        ``SIGTERM`` shutdown.

    Raises:
        ValueError: If both ``server_config`` and ``write_config`` are
            ``None``.
        FileNotFoundError: If the Bazel runfile binary is missing or
            :data:`DEFAULT_SERVER_COMMAND` cannot be found on ``PATH``.
    """
    if server_config is None and write_config is None:
        raise ValueError(
            'Either server_config or write_config must be provided'
        )

    server_cmd = resolve_server_command()

    with contextlib.ExitStack() as stack:
        sigterm_received = False
        if (
            hasattr(signal, 'SIGTERM')
            and threading.current_thread() is threading.main_thread()
        ):

            def _handle_sigterm(_signum: int, _frame: FrameType | None) -> None:
                nonlocal sigterm_received
                sigterm_received = True

            prev_sigterm = signal.signal(signal.SIGTERM, _handle_sigterm)
            if prev_sigterm is not None:
                stack.callback(signal.signal, signal.SIGTERM, prev_sigterm)

        if server_config is not None:
            config_path = server_config
        else:
            assert write_config is not None
            with tempfile.NamedTemporaryFile(
                mode='wb', delete=False
            ) as temp_file:
                temp_path = Path(temp_file.name)
            stack.callback(temp_path.unlink, missing_ok=True)
            write_config(temp_path)
            config_path = temp_path

        if sigterm_received:
            _LOG.info('Stopping unit test server...')
            return 0

        cmd = [server_cmd, '-config', str(config_path)]
        if server_port is not None:
            cmd.extend(['-port', str(server_port)])
        proc = stack.enter_context(subprocess.Popen(cmd))
        stack.callback(_terminate_child, proc)

        while not sigterm_received:
            try:
                return proc.wait(timeout=_WAIT_POLL_INTERVAL_S)
            except subprocess.TimeoutExpired:
                continue

        _LOG.info('Stopping unit test server...')
        return 0


def main(
    default_port: int,
    write_config: Callable[[Path], None],
    description: str | None = None,
    argv: Sequence[str] | None = None,
) -> int:
    """CLI entry point for target-specific unit test servers.

    Configures logging via ``pw_cli.log.install`` and launches the server,
    returning ``0`` cleanly on both ``KeyboardInterrupt`` (``SIGINT``) and
    ``SIGTERM``.

    Args:
        default_port: Default TCP port for ``--server-port``.
        write_config: Callback populating a temporary server config file when
            ``--server-config`` is not supplied.
        description: Optional CLI description for ``--help``.
        argv: Optional argument list; defaults to ``sys.argv[1:]``.

    Returns:
        Exit code returned by ``pw_target_runner_server``, or ``0`` on clean
        ``SIGINT`` / ``SIGTERM`` shutdown.
    """
    args = create_argument_parser(
        default_port=default_port,
        description=description,
    ).parse_args(argv)
    pw_cli.log.install(level=logging.DEBUG if args.verbose else logging.INFO)
    try:
        return launch_server(
            server_config=args.server_config,
            server_port=args.server_port,
            write_config=write_config,
        )
    except KeyboardInterrupt:
        _LOG.info('Stopping unit test server...')
        return 0
