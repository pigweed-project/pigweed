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
"""Flashes and runs pw_unit_test binaries on STM32 Nucleo-F103RB boards."""

from __future__ import annotations

import argparse
from pathlib import Path
import sys

from pw_probe_rs_target_utils import unit_test_runner as _shared

from stm32_nucleo_f103_utils import BOARD_CONFIG

DEFAULT_CHIP = BOARD_CONFIG.default_chip


def parse_args() -> argparse.Namespace:
    """Parses CLI arguments for the unit test runner."""
    return _shared.create_runner_parser(
        BOARD_CONFIG, description=__doc__
    ).parse_args()


def run_device_test(
    binary: Path,
    baud: int = BOARD_CONFIG.default_baud,
    test_timeout: float = BOARD_CONFIG.default_test_timeout_s,
    chip: str = DEFAULT_CHIP,
    stlink_serial: str | None = None,
    port: str | None = None,
) -> bool:
    """Flashes `binary`, captures serial output, and verifies test results."""
    return _shared.run_device_test(
        config=BOARD_CONFIG,
        binary=binary,
        baud=baud,
        test_timeout=test_timeout,
        chip=chip,
        serial_number=stlink_serial,
        port=port,
    )


def main() -> int:
    """CLI entry point."""
    return _shared.runner_main(BOARD_CONFIG, description=__doc__)


if __name__ == '__main__':
    sys.exit(main())
