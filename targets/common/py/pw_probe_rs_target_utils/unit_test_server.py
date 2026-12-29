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
"""Launches a pw_target_runner server for probe-rs targets."""

from __future__ import annotations

from collections.abc import Sequence
import logging
from pathlib import Path
import shutil
import sys

from pw_target_runner import server as target_runner_server

from pw_probe_rs_target_utils import _runfiles, device_detector
from pw_probe_rs_target_utils.config import ProbeRsTargetConfig

_LOG = logging.getLogger(__name__)


def resolve_runner_command(
    config: ProbeRsTargetConfig,
    fallback_script: Path | None = None,
) -> tuple[str, list[str]]:
    """Resolves the target's unit test runner executable and prefix args.

    Raises:
        FileNotFoundError: If running inside Bazel with
            ``config.runner_runfile_module`` present, but the binary cannot be
            located on disk.
    """
    if config.runner_runfile_module:
        resolved = _runfiles.resolve_optional_runfile(
            config.runner_runfile_module
        )
        if resolved is not None:
            return (resolved, [])

    if (
        fallback_script is not None
        and shutil.which(config.runner_console_script) is None
    ):
        return (sys.executable, [str(fallback_script.resolve())])

    return (config.runner_console_script, [])


def write_server_config(
    config_path: Path,
    config: ProbeRsTargetConfig,
    fallback_script: Path | None = None,
) -> None:
    """Writes a `pw_target_runner_server` config for all detected boards."""
    runner_cmd, prefix_args = resolve_runner_command(
        config, fallback_script=fallback_script
    )
    boards = device_detector.detect_boards(config)
    if not boards:
        _LOG.critical('No attached %s boards detected', config.board_name)
        sys.exit(1)

    runners: list[target_runner_server.RunnerEntry] = []
    for board in boards:
        runner_args = [*prefix_args, '--port', board.dev_name]
        if board.serial_number:
            runner_args.extend([config.serial_flag, board.serial_number])
        runners.append(
            target_runner_server.RunnerEntry(
                command=runner_cmd, args=tuple(runner_args)
            )
        )
    config_path.write_text(
        target_runner_server.generate_server_config(runners),
        encoding='utf-8',
    )


def launch_server(
    server_config: Path | None,
    server_port: int | None,
    config: ProbeRsTargetConfig,
    fallback_script: Path | None = None,
) -> int:
    """Launches `pw_target_runner_server` for `config`."""
    return target_runner_server.launch_server(
        server_config=server_config,
        server_port=server_port,
        write_config=lambda path: write_server_config(
            path, config, fallback_script=fallback_script
        ),
    )


def server_main(
    config: ProbeRsTargetConfig,
    fallback_script: Path | None = None,
    description: str | None = None,
    argv: Sequence[str] | None = None,
) -> int:
    """CLI entry point for a probe-rs target unit test server."""
    return target_runner_server.main(
        default_port=config.default_server_port,
        write_config=lambda path: write_server_config(
            path, config, fallback_script=fallback_script
        ),
        description=description,
        argv=argv,
    )
