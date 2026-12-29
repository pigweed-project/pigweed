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
"""Detects attached STM32 Nucleo boards connected via ST-LINK USB."""

from __future__ import annotations

from pw_probe_rs_target_utils import device_detector as _shared
from pw_probe_rs_target_utils.device_detector import (
    BoardInfo,
    VALID_SERIAL_RE,
    normalize_device_name,
)

from stm32_nucleo_f103_utils import BOARD_CONFIG

__all__ = [
    'BoardInfo',
    'VALID_SERIAL_RE',
    'detect_boards',
    'main',
    'normalize_device_name',
]


def detect_boards() -> list[BoardInfo]:
    """Detects attached ST-LINK boards exposing a Virtual COM Port."""
    return _shared.detect_boards(BOARD_CONFIG)


def main() -> None:
    """Detects and logs attached STM32 Nucleo boards."""
    _shared.detect_main(BOARD_CONFIG)


if __name__ == '__main__':
    main()
