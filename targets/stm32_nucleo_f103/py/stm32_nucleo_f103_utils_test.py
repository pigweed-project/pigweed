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
"""Unit tests for stm32_nucleo_f103_utils board configuration and wrappers."""

from __future__ import annotations

from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from pw_probe_rs_target_utils import (
    _runfiles as shared_runfiles,
    device_detector as shared_detector,
    unit_test_server as shared_server,
)

from stm32_nucleo_f103_utils import (
    BOARD_CONFIG,
    device_detector,
    flasher,
    unit_test_client,
    unit_test_server,
)
from stm32_nucleo_f103_utils.device_detector import BoardInfo


# pylint: disable=protected-access
class Stm32NucleoF103UtilsTest(unittest.TestCase):
    """Tests STM32 Nucleo-F103RB board config wiring and wrappers."""

    def test_detect_boards_deduplicates_dual_vcp_stlink(self) -> None:
        """Verifies Dual-VCP ST-LINK probes select primary USB interface."""
        ports = [
            SimpleNamespace(
                device='COM10',
                location='1-2:1.4',
                serial_number='00290035',
                vid=0x0483,
                pid=0x374F,
            ),
            SimpleNamespace(
                device='COM5',
                location='1-3:1.2',
                serial_number='066DFF55',
                vid=0x0483,
                pid=0x374B,
            ),
            SimpleNamespace(
                device='COM2',
                location='1-2:1.2',
                serial_number='00290035',
                vid=0x0483,
                pid=0x374F,
            ),
        ]
        with mock.patch('serial.tools.list_ports.comports', return_value=ports):
            boards = device_detector.detect_boards()
        self.assertEqual(
            boards,
            [
                BoardInfo(
                    dev_name='COM2',
                    serial_number='00290035',
                    vendor_id=0x0483,
                    product_id=0x374F,
                ),
                BoardInfo(
                    dev_name='COM5',
                    serial_number='066DFF55',
                    vendor_id=0x0483,
                    product_id=0x374B,
                ),
            ],
        )

    def test_select_board_uses_stlink_defaults(self) -> None:
        """Verifies select_board applies ST-LINK VID/PID defaults."""
        with mock.patch.object(
            shared_detector, 'detect_boards', return_value=[]
        ):
            board = flasher.select_board(
                stlink_serial='066DFF55', port='/dev/ttyUSB0'
            )
        self.assertEqual(board.vendor_id, 0x0483)
        self.assertEqual(board.product_id, 0x374B)
        self.assertEqual(board.serial_number, '066DFF55')
        self.assertEqual(board.dev_name, '/dev/ttyUSB0')

    def test_flash_parser_accepts_stlink_serial_flag(self) -> None:
        """Verifies CLI parser preserves --stlink-serial and default chip."""
        args = flasher.create_flash_parser().parse_args(
            ['--stlink-serial', 'ABC123', 'fw.elf']
        )
        self.assertEqual(args.chip, 'STM32F103RB')
        self.assertEqual(args.stlink_serial, 'ABC123')
        self.assertEqual(args.binary, Path('fw.elf'))

    def test_write_server_config_writes_stlink_serial_once(self) -> None:
        """Verifies write_server_config emits --stlink-serial only when set."""
        fake_boards = [
            BoardInfo('/dev/ttyACM0', 'SN001', 0x0483, 0x374B),
            BoardInfo('/dev/ttyACM1', None, 0x0483, 0x374B),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            cfg_path = Path(tmp) / 'server.cfg'
            with (
                mock.patch.object(shared_runfiles, 'runfiles', None),
                mock.patch.object(
                    shared_server.shutil,
                    'which',
                    return_value='/usr/bin/stm32_nucleo_f103_unit_test_runner',
                ),
                mock.patch.object(
                    shared_detector, 'detect_boards', return_value=fake_boards
                ),
            ):
                unit_test_server.write_server_config(cfg_path)
            contents = cfg_path.read_text(encoding='utf-8')
            self.assertEqual(contents.count('runner {'), 2)
            self.assertEqual(contents.count('--stlink-serial'), 1)
            self.assertIn('args: "/dev/ttyACM0"', contents)
            self.assertIn('args: "SN001"', contents)
            self.assertIn('args: "/dev/ttyACM1"', contents)

    def test_bazel_runner_runfile_resolves(self) -> None:
        """Verifies unit_test_runner_runfile resolves under Bazel."""
        if shared_runfiles.runfiles is None:
            self.skipTest('python.runfiles not available outside Bazel')
        cmd, prefix = shared_server.resolve_runner_command(BOARD_CONFIG)
        self.assertEqual(prefix, [])
        self.assertTrue(Path(cmd).is_file())

    def test_launch_client_uses_board_config(self) -> None:
        """Verifies launch_client passes STM32 server port and suggestion."""
        with mock.patch.object(
            unit_test_client._shared,
            'launch_client',
            return_value=0,
        ) as launch_mock:
            rc = unit_test_client.launch_client('status_test.elf')
        self.assertEqual(rc, 0)
        launch_mock.assert_called_once_with(
            'status_test.elf', 34174, BOARD_CONFIG
        )

    def test_launch_client_accepts_path_binary(self) -> None:
        """Verifies launch_client accepts Path binaries."""
        binary = Path('status_test.elf')
        with mock.patch.object(
            unit_test_client._shared,
            'launch_client',
            return_value=0,
        ) as launch_mock:
            rc = unit_test_client.launch_client(binary)
        self.assertEqual(rc, 0)
        launch_mock.assert_called_once_with(binary, 34174, BOARD_CONFIG)


if __name__ == '__main__':
    unittest.main()
