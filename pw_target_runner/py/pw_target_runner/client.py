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
"""Client helpers for forwarding test binaries to pw_target_runner_server."""

from __future__ import annotations

import argparse
from collections.abc import Sequence
from pathlib import Path
import subprocess

from pw_target_runner import _runfiles

#: Fallback client executable name resolved via ``PATH`` outside Bazel.
DEFAULT_CLIENT_COMMAND = 'pw_target_runner_client'
_CLIENT_RUNFILE_MODULE = 'pw_target_runner.client_runfile'


def resolve_client_command() -> str:
    """Returns the Bazel runfiles client binary path or the ``PATH`` fallback.

    Returns:
        Path to the Bazel-built ``pw_target_runner_client`` binary when running
        under Bazel, or :data:`DEFAULT_CLIENT_COMMAND` outside Bazel.

    Raises:
        FileNotFoundError: If running inside Bazel with the generated
            ``pw_target_runner.client_runfile`` module present, but the binary
            cannot be found on disk.
    """
    return _runfiles.resolve_runfile_command(
        _CLIENT_RUNFILE_MODULE,
        DEFAULT_CLIENT_COMMAND,
    )


def create_argument_parser(
    default_port: int,
    description: str | None = None,
) -> argparse.ArgumentParser:
    """Creates an argument parser for a ``pw_target_runner`` client CLI.

    Args:
        default_port: Default TCP port for ``--server-port``.
        description: Optional CLI description; defaults to this module's
            docstring.

    Returns:
        Configured ``ArgumentParser`` accepting a positional ``binary`` path and
        optional ``--server-port``.
    """
    parser = argparse.ArgumentParser(description=description or __doc__)
    parser.add_argument(
        'binary',
        type=Path,
        help='Target test ELF binary to execute',
    )
    parser.add_argument(
        '--server-port',
        type=int,
        default=default_port,
        help='Port the pw_target_runner server is listening on',
    )
    return parser


def launch_client(
    binary: Path | str,
    server_port: int,
    server_suggestion: str | None = None,
    runner_args: Sequence[str] = (),
) -> int:
    """Forwards a test binary request to ``pw_target_runner_client``.

    Args:
        binary: Path to the target test ELF binary to run.
        server_port: TCP port the ``pw_target_runner_server`` is listening on.
        server_suggestion: Suggested command displayed if no server is running.
            Only forwarded when invoking the Bazel-built client binary; ignored
            when falling back to :data:`DEFAULT_CLIENT_COMMAND` on ``PATH``
            (prebuilt CIPD client binaries predate ``-server_suggestion``, and
            Bazel server suggestions are Bazel-specific).
        runner_args: Extra per-request arguments forwarded via repeated
            ``-runner_arg`` flags.

    Returns:
        Exit code returned by ``pw_target_runner_client``.

    Raises:
        FileNotFoundError: If the Bazel runfile binary is missing or
            :data:`DEFAULT_CLIENT_COMMAND` cannot be found on ``PATH``.
    """
    client_cmd = resolve_client_command()
    cmd = [
        client_cmd,
        '-binary',
        str(binary),
        '-port',
        str(server_port),
    ]
    for arg in runner_args:
        cmd.extend(['-runner_arg', arg])
    # The prebuilt CIPD pw_target_runner_client binary predates the
    # -server_suggestion flag, and Bazel server suggestions are Bazel-specific.
    if server_suggestion and client_cmd != DEFAULT_CLIENT_COMMAND:
        cmd.extend(['-server_suggestion', server_suggestion])
    return subprocess.run(cmd, check=False).returncode


def main(
    default_port: int,
    server_suggestion: str | None = None,
    description: str | None = None,
    argv: Sequence[str] | None = None,
) -> int:
    """CLI entry point for target-specific unit test clients.

    Args:
        default_port: Default TCP port for ``--server-port``.
        server_suggestion: Suggested command displayed if no server is running
            (forwarded only when using the Bazel-built client binary; see
            :func:`launch_client`).
        description: Optional CLI description for ``--help``.
        argv: Optional argument list; defaults to ``sys.argv[1:]``.

    Returns:
        Exit code returned by ``pw_target_runner_client``.
    """
    args = create_argument_parser(
        default_port=default_port,
        description=description,
    ).parse_args(argv)
    return launch_client(
        binary=args.binary,
        server_port=args.server_port,
        server_suggestion=server_suggestion,
    )
