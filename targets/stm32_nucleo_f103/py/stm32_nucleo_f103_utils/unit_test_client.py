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
"""Launches a pw_target_runner client for STM32 Nucleo-F103RB tests."""

from __future__ import annotations

from pathlib import Path
import sys

from pw_probe_rs_target_utils import unit_test_client as _shared

from stm32_nucleo_f103_utils import BOARD_CONFIG

SERVER_RUNNER_CMD = BOARD_CONFIG.bazel_server_command


def launch_client(
    binary: Path | str,
    server_port: int = BOARD_CONFIG.default_server_port,
) -> int:
    """Forwards a test binary request to `pw_target_runner_client`."""
    return _shared.launch_client(binary, server_port, BOARD_CONFIG)


def main() -> int:
    """Sends a test execution request to the unit_test_server."""
    return _shared.client_main(BOARD_CONFIG, description=__doc__)


if __name__ == '__main__':
    sys.exit(main())
