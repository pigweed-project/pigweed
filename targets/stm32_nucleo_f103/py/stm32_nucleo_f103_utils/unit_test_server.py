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
"""Launches a pw_target_runner server for STM32 Nucleo-F103RB testing."""

from __future__ import annotations

from pathlib import Path
import sys

from pw_probe_rs_target_utils import unit_test_server as _shared

from stm32_nucleo_f103_utils import BOARD_CONFIG

DEFAULT_PORT = BOARD_CONFIG.default_server_port
_FALLBACK_RUNNER_SCRIPT = (
    Path(__file__).resolve().with_name('unit_test_runner.py')
)


def write_server_config(config_path: Path) -> None:
    """Writes a server config file for all detected Nucleo boards."""
    _shared.write_server_config(
        config_path,
        BOARD_CONFIG,
        fallback_script=_FALLBACK_RUNNER_SCRIPT,
    )


def launch_server(
    server_config: Path | None,
    server_port: int | None,
) -> int:
    """Launches `pw_target_runner_server`."""
    return _shared.launch_server(
        server_config=server_config,
        server_port=server_port,
        config=BOARD_CONFIG,
        fallback_script=_FALLBACK_RUNNER_SCRIPT,
    )


def main() -> int:
    """CLI entry point."""
    return _shared.server_main(
        BOARD_CONFIG,
        fallback_script=_FALLBACK_RUNNER_SCRIPT,
        description=__doc__,
    )


if __name__ == '__main__':
    sys.exit(main())
