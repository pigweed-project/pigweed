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
"""Flashes binaries to an attached STM32 Nucleo-F103RB board via probe-rs."""

from __future__ import annotations

import argparse
from pathlib import Path
import sys

from pw_probe_rs_target_utils import flasher as _shared
from pw_probe_rs_target_utils.device_detector import BoardInfo
from pw_probe_rs_target_utils.flasher import resolve_binary_path

from stm32_nucleo_f103_utils import BOARD_CONFIG

DEFAULT_CHIP = BOARD_CONFIG.default_chip
DEFAULT_PROBE_TIMEOUT_S = BOARD_CONFIG.default_probe_timeout_s

__all__ = [
    'BoardInfo',
    'DEFAULT_CHIP',
    'DEFAULT_PROBE_TIMEOUT_S',
    'create_flash_parser',
    'download_binary',
    'flash',
    'main',
    'reset_board',
    'resolve_binary_path',
    'select_board',
]


def select_board(
    stlink_serial: str | None = None,
    port: str | None = None,
    probe: str | None = None,
) -> BoardInfo:
    """Selects a connected STM32 Nucleo board matching optional filters."""
    return _shared.select_board(
        BOARD_CONFIG,
        serial_number=stlink_serial,
        port=port,
        probe=probe,
    )


def download_binary(
    binary: Path,
    board: BoardInfo,
    chip: str = DEFAULT_CHIP,
) -> bool:
    """Downloads `binary` onto `board` and leaves the target halted."""
    return _shared.download_binary(binary, board, BOARD_CONFIG, chip=chip)


def reset_board(
    board: BoardInfo,
    chip: str = DEFAULT_CHIP,
) -> bool:
    """Resets `board` so flashed firmware starts running."""
    return _shared.reset_board(board, BOARD_CONFIG, chip=chip)


def flash(
    binary: Path,
    board: BoardInfo,
    chip: str = DEFAULT_CHIP,
) -> bool:
    """Downloads `binary` to `board` and resets the MCU to start execution."""
    return _shared.flash(binary, board, BOARD_CONFIG, chip=chip)


def create_flash_parser() -> argparse.ArgumentParser:
    """Creates argument parser for the STM32 Nucleo-F103 flasher."""
    return _shared.create_flash_parser(BOARD_CONFIG, description=__doc__)


def main() -> int:
    """CLI entry point for flashing an STM32 Nucleo-F103RB binary."""
    return _shared.flash_main(BOARD_CONFIG, description=__doc__)


if __name__ == '__main__':
    sys.exit(main())
