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
"""Unit tests for pw_probe_rs_target_utils."""

from __future__ import annotations

from collections.abc import Callable, Iterator
import contextlib
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
from typing import Any
import unittest
from unittest import mock

from pw_unit_test import serial_test_runner

from pw_probe_rs_target_utils import (
    _runfiles,
    device_detector,
    flasher,
    unit_test_client,
    unit_test_runner,
    unit_test_server,
)
from pw_probe_rs_target_utils.config import ProbeRsTargetConfig
from pw_probe_rs_target_utils.device_detector import BoardInfo

_TEST_CONFIG = ProbeRsTargetConfig(
    board_name='TI LaunchPad MSPM0G3507',
    probe_name='XDS110',
    vendor_id=0x0451,
    product_ids=frozenset({0xBEF3, 0xBEF4}),
    default_product_id=0xBEF3,
    default_chip='MSPM0G3507',
    serial_flag='--xds-serial',
    default_server_port=34175,
    bazel_server_command='bazelisk run //targets/example:unit_test_server',
    runner_console_script='example_unit_test_runner',
    runner_runfile_module='example_utils.unit_test_runner_runfile',
    preferred_interface_substrings=('application/user uart',),
    deprioritized_interface_substrings=('auxiliary data port',),
)

_TEST_BOARD = BoardInfo(
    dev_name='/dev/ttyACM0',
    serial_number='MG350001',
    vendor_id=0x0451,
    product_id=0xBEF3,
)


@contextlib.contextmanager
def _workspace_and_cwd() -> Iterator[tuple[Path, Path]]:
    """Provides isolated workspace and cwd directories with cwd switched."""
    with (
        tempfile.TemporaryDirectory() as ws_tmp,
        tempfile.TemporaryDirectory() as cwd_tmp,
    ):
        ws_dir = Path(ws_tmp)
        cwd_dir = Path(cwd_tmp)
        orig_cwd = Path.cwd()
        os.chdir(cwd_dir)
        try:
            with mock.patch.dict(
                os.environ, {'BUILD_WORKING_DIRECTORY': str(ws_dir)}
            ):
                yield ws_dir, cwd_dir
        finally:
            os.chdir(orig_cwd)


# pylint: disable=protected-access
class DeviceDetectorTest(unittest.TestCase):
    """Tests USB board detection, sorting, normalization, and deduplication."""

    def test_probe_selector_with_serial(self) -> None:
        """Verifies BoardInfo.probe_selector includes the serial number."""
        board = BoardInfo(
            dev_name='/dev/ttyACM0',
            serial_number='MG350001',
            vendor_id=0x0451,
            product_id=0xBEF3,
        )
        self.assertEqual(board.probe_selector(), '0451:bef3:MG350001')

    def test_probe_selector_without_serial(self) -> None:
        """Verifies BoardInfo.probe_selector omits serial when None."""
        board = BoardInfo(
            dev_name='/dev/ttyACM0',
            serial_number=None,
            vendor_id=0x0451,
            product_id=0xBEF4,
        )
        self.assertEqual(board.probe_selector(), '0451:bef4')

    def test_board_info_requires_vid_and_pid(self) -> None:
        """Verifies BoardInfo requires explicit vendor_id and product_id."""
        board_cls: Any = BoardInfo
        with self.assertRaises(TypeError):
            board_cls(  # pylint: disable=no-value-for-parameter
                '/dev/ttyACM0', 'MG350001'
            )

    def test_detect_boards_prefers_app_uart_when_windows_location_none(
        self,
    ) -> None:
        """Verifies Windows location=None selects App UART over Aux COM10."""
        win_ports = [
            SimpleNamespace(
                device='COM10',
                vid=0x0451,
                pid=0xBEF3,
                serial_number='MG350002',
                location=None,
                description='XDS110 Class Auxiliary Data Port (COM10)',
                interface=None,
            ),
            SimpleNamespace(
                device='COM9',
                vid=0x0451,
                pid=0xBEF3,
                serial_number='MG350002',
                location=None,
                description='XDS110 Class Application/User UART (COM9)',
                interface=None,
            ),
        ]
        with mock.patch(
            'serial.tools.list_ports.comports', return_value=win_ports
        ):
            boards = device_detector.detect_boards(_TEST_CONFIG)
        self.assertEqual(
            boards,
            [
                BoardInfo(
                    dev_name='COM9',
                    serial_number='MG350002',
                    vendor_id=0x0451,
                    product_id=0xBEF3,
                )
            ],
        )

    def test_detect_boards_natural_com_sort_without_descriptions(self) -> None:
        """Verifies COM9 sorts before COM10 even without interface labels."""
        win_ports = [
            SimpleNamespace(
                device='COM10',
                vid=0x0451,
                pid=0xBEF3,
                serial_number='MG350002',
                location=None,
                description=None,
                interface=None,
            ),
            SimpleNamespace(
                device='COM9',
                vid=0x0451,
                pid=0xBEF3,
                serial_number='MG350002',
                location=None,
                description=None,
                interface=None,
            ),
        ]
        with mock.patch(
            'serial.tools.list_ports.comports', return_value=win_ports
        ):
            boards = device_detector.detect_boards(_TEST_CONFIG)
        self.assertEqual([b.dev_name for b in boards], ['COM9'])

    def test_detect_boards_deduplicates_empty_or_missing_serial_by_location(
        self,
    ) -> None:
        """Verifies empty/None serials dedup by base location with no warn."""
        for empty_serial in ('', None):
            with self.subTest(serial_number=empty_serial):
                ports = [
                    SimpleNamespace(
                        device='/dev/ttyACM1',
                        vid=0x0451,
                        pid=0xBEF3,
                        serial_number=empty_serial,
                        location='1-2:1.3',
                    ),
                    SimpleNamespace(
                        device='/dev/ttyACM0',
                        vid=0x0451,
                        pid=0xBEF3,
                        serial_number=empty_serial,
                        location='1-2:1.0',
                    ),
                ]
                with (
                    mock.patch(
                        'serial.tools.list_ports.comports', return_value=ports
                    ),
                    mock.patch.object(device_detector._LOG, 'warning') as warn,
                ):
                    boards = device_detector.detect_boards(_TEST_CONFIG)
                warn.assert_not_called()
                self.assertEqual(
                    boards,
                    [
                        BoardInfo(
                            dev_name='/dev/ttyACM0',
                            serial_number=None,
                            vendor_id=0x0451,
                            product_id=0xBEF3,
                        )
                    ],
                )

    def test_detect_boards_invalid_serial_warns_and_dedups_by_location(
        self,
    ) -> None:
        """Verifies invalid serials warn once per board without merging hubs."""
        ports = [
            SimpleNamespace(
                device='/dev/ttyACM1',
                vid=0x0451,
                pid=0xBEF3,
                serial_number='066B bad serial',
                location='1-2:1.3',
            ),
            SimpleNamespace(
                device='/dev/ttyACM0',
                vid=0x0451,
                pid=0xBEF3,
                serial_number='066B bad serial',
                location='1-2:1.0',
            ),
            SimpleNamespace(
                device='/dev/ttyACM2',
                vid=0x0451,
                pid=0xBEF4,
                serial_number='066B bad serial',
                location='1-3:1.0',
            ),
        ]
        with (
            mock.patch('serial.tools.list_ports.comports', return_value=ports),
            mock.patch.object(device_detector._LOG, 'warning') as warn,
        ):
            boards = device_detector.detect_boards(_TEST_CONFIG)
        self.assertEqual(warn.call_count, 2)
        self.assertEqual(
            boards,
            [
                BoardInfo(
                    dev_name='/dev/ttyACM0',
                    serial_number=None,
                    vendor_id=0x0451,
                    product_id=0xBEF3,
                ),
                BoardInfo(
                    dev_name='/dev/ttyACM2',
                    serial_number=None,
                    vendor_id=0x0451,
                    product_id=0xBEF4,
                ),
            ],
        )

    def test_detect_boards_normalizes_macos_tty_and_deduplicates(self) -> None:
        """Verifies macOS /dev/tty.* normalizes to /dev/cu.* and dedups."""
        mac_ports = [
            SimpleNamespace(
                device='/dev/tty.usbmodemMG3500024',
                location='20-1',
                serial_number='MG350002',
                vid=0x0451,
                pid=0xBEF3,
            ),
            SimpleNamespace(
                device='/dev/tty.usbmodemMG3500021',
                location='20-1',
                serial_number='MG350002',
                vid=0x0451,
                pid=0xBEF3,
            ),
        ]
        with mock.patch(
            'serial.tools.list_ports.comports', return_value=mac_ports
        ):
            boards = device_detector.detect_boards(_TEST_CONFIG)
        self.assertEqual(
            boards,
            [
                BoardInfo(
                    dev_name='/dev/cu.usbmodemMG3500021',
                    serial_number='MG350002',
                    vendor_id=0x0451,
                    product_id=0xBEF3,
                )
            ],
        )


class BoardSelectionTest(unittest.TestCase):
    """Tests flasher.select_board() filtering, normalization, and validation."""

    def test_select_board_normalizes_macos_detected_port(self) -> None:
        """Verifies select_board matches normalized macOS /dev/tty.* ports."""
        mac_ports = [
            SimpleNamespace(
                device='/dev/tty.usbmodemMG3500021',
                vid=0x0451,
                pid=0xBEF3,
                serial_number='MG350002',
                location='20-1.1',
            ),
        ]
        with mock.patch(
            'serial.tools.list_ports.comports', return_value=mac_ports
        ):
            selected = flasher.select_board(
                _TEST_CONFIG, port='/dev/tty.usbmodemMG3500021'
            )
        self.assertEqual(selected.dev_name, '/dev/cu.usbmodemMG3500021')
        self.assertEqual(selected.serial_number, 'MG350002')

    def test_select_board_normalizes_macos_port_with_explicit_probe(
        self,
    ) -> None:
        """Verifies select_board normalizes /dev/tty.* with --probe."""
        via_probe = flasher.select_board(
            _TEST_CONFIG,
            probe='0451:bef3:MG350002',
            port='/dev/tty.usbmodemMG3500021',
        )
        self.assertEqual(via_probe.dev_name, '/dev/cu.usbmodemMG3500021')

    def test_select_board_normalizes_macos_port_with_serial_fallback(
        self,
    ) -> None:
        """Verifies select_board normalizes /dev/tty.* on serial fallback."""
        with mock.patch('serial.tools.list_ports.comports', return_value=[]):
            via_serial = flasher.select_board(
                _TEST_CONFIG,
                serial_number='MG350002',
                port='/dev/tty.usbmodemMG3500021',
            )
        self.assertEqual(via_serial.dev_name, '/dev/cu.usbmodemMG3500021')

    def test_select_board_filters_by_serial(self) -> None:
        """Verifies select_board filters detected boards by serial number."""
        fake_boards = [
            BoardInfo('/dev/ttyACM0', 'SER_A', 0x0451, 0xBEF3),
            BoardInfo('/dev/ttyACM1', 'SER_B', 0x0451, 0xBEF4),
        ]
        with mock.patch.object(
            device_detector, 'detect_boards', return_value=fake_boards
        ):
            selected = flasher.select_board(_TEST_CONFIG, serial_number='SER_B')
        self.assertEqual(selected.dev_name, '/dev/ttyACM1')
        self.assertEqual(selected.product_id, 0xBEF4)

    def test_select_board_filters_by_port(self) -> None:
        """Verifies select_board filters detected boards by serial port."""
        fake_boards = [
            BoardInfo('/dev/ttyACM0', 'SER_A', 0x0451, 0xBEF3),
            BoardInfo('/dev/ttyACM1', 'SER_B', 0x0451, 0xBEF4),
        ]
        with mock.patch.object(
            device_detector, 'detect_boards', return_value=fake_boards
        ):
            selected = flasher.select_board(_TEST_CONFIG, port='/dev/ttyACM0')
        self.assertEqual(selected.serial_number, 'SER_A')

    def test_select_board_rejects_invalid_serial(self) -> None:
        """Verifies select_board rejects serials with invalid characters."""
        with self.assertRaises(ValueError):
            flasher.select_board(_TEST_CONFIG, serial_number='066B:extra')

    def test_select_board_raises_when_no_boards_detected(self) -> None:
        """Verifies select_board raises RuntimeError when none are attached."""
        with mock.patch.object(
            device_detector, 'detect_boards', return_value=[]
        ):
            with self.assertRaises(RuntimeError):
                flasher.select_board(_TEST_CONFIG)

    def test_select_board_preserves_detected_pid_on_port_override(
        self,
    ) -> None:
        """Verifies --port override keeps the detected probe VID/PID."""
        detected = [BoardInfo('/dev/ttyACM0', 'SER_ALT', 0x0451, 0xBEF4)]
        with mock.patch.object(
            device_detector, 'detect_boards', return_value=detected
        ):
            board = flasher.select_board(
                _TEST_CONFIG,
                serial_number='SER_ALT',
                port='/dev/ttyUSB0',
            )
        self.assertEqual(board.dev_name, '/dev/ttyUSB0')
        self.assertEqual(board.serial_number, 'SER_ALT')
        self.assertEqual(board.vendor_id, 0x0451)
        self.assertEqual(board.product_id, 0xBEF4)

    def test_select_board_parses_two_part_probe_with_serial(self) -> None:
        """Verifies <vid>:<pid> selector combines with serial_number."""
        board = flasher.select_board(
            _TEST_CONFIG, probe='0451:bef4', serial_number='ABC123'
        )
        self.assertEqual(board.vendor_id, 0x0451)
        self.assertEqual(board.product_id, 0xBEF4)
        self.assertEqual(board.serial_number, 'ABC123')

    def test_select_board_accepts_three_part_probe_matching_serial(
        self,
    ) -> None:
        """Verifies <vid>:<pid>:<serial> succeeds with matching serial arg."""
        matching = flasher.select_board(
            _TEST_CONFIG, probe='0451:bef4:ABC123', serial_number='ABC123'
        )
        self.assertEqual(matching.serial_number, 'ABC123')

    def test_select_board_rejects_conflicting_probe_and_serial(self) -> None:
        """Verifies conflicting probe and serial_number arguments raise."""
        with self.assertRaises(ValueError):
            flasher.select_board(
                _TEST_CONFIG, probe='0451:bef4:ABC123', serial_number='XYZ999'
            )

    def test_select_board_rejects_malformed_probe_selectors(self) -> None:
        """Verifies malformed --probe selectors raise ValueError."""
        for invalid in (
            '',
            '0451',
            ':bef3',
            '0451:',
            '0451:bef3:',
            'zzzz:bef3',
            '10000:bef3',
            '0451:bef3:bad;serial',
        ):
            with self.subTest(probe=invalid):
                with self.assertRaises(ValueError):
                    flasher.select_board(_TEST_CONFIG, probe=invalid)

    def test_select_board_unmatched_port_raises(self) -> None:
        """Verifies --port without serial raises if unmatched."""
        with mock.patch.object(
            device_detector,
            'detect_boards',
            return_value=[BoardInfo('/dev/ttyACM0', 'SER_A', 0x0451, 0xBEF3)],
        ):
            with self.assertRaises(RuntimeError):
                flasher.select_board(_TEST_CONFIG, port='/dev/ttyACM99')


class PathAndProbeRsResolutionTest(unittest.TestCase):
    """Tests probe-rs and relative binary path resolution."""

    def test_resolve_probe_rs_bazel_runfile_smoke(self) -> None:
        """Verifies live Bazel probe_rs_runfile resolves to a real file."""
        if (
            _runfiles.runfiles is None
            or importlib.util.find_spec(flasher._PROBE_RS_RUNFILE_MODULE)
            is None
        ):
            self.skipTest('Bazel probe_rs_runfile not active in this build')
        resolved = flasher.resolve_probe_rs()
        self.assertIsNotNone(resolved)
        assert resolved is not None
        self.assertTrue(Path(resolved).is_file())

    def test_resolve_probe_rs_prefers_runfile(self) -> None:
        """Verifies resolve_probe_rs returns the Bazel runfile when present."""
        with tempfile.TemporaryDirectory() as tmp:
            fake_bin = Path(tmp) / 'probe-rs'
            fake_bin.write_bytes(b'#!/bin/sh\n')
            fake_rf = mock.Mock()
            fake_rf.Rlocation.return_value = str(fake_bin)
            fake_runfiles = mock.Mock()
            fake_runfiles.Create.return_value = fake_rf
            fake_mod = mock.Mock(RLOCATION=('probe_rs/probe-rs', ''))
            with (
                mock.patch.object(_runfiles, 'runfiles', fake_runfiles),
                mock.patch.object(
                    _runfiles.importlib, 'import_module', return_value=fake_mod
                ),
            ):
                self.assertEqual(flasher.resolve_probe_rs(), str(fake_bin))

    def test_resolve_probe_rs_raises_on_missing_runfile_binary(self) -> None:
        """Verifies missing Bazel runfile binary raises FileNotFoundError."""
        with tempfile.TemporaryDirectory() as tmp:
            missing_rf = mock.Mock()
            missing_rf.Rlocation.return_value = str(Path(tmp) / 'missing-bin')
            missing_runfiles = mock.Mock()
            missing_runfiles.Create.return_value = missing_rf
            fake_mod = mock.Mock(RLOCATION=('probe_rs/probe-rs', ''))
            with (
                mock.patch.object(_runfiles, 'runfiles', missing_runfiles),
                mock.patch.object(
                    _runfiles.importlib, 'import_module', return_value=fake_mod
                ),
            ):
                with self.assertRaises(FileNotFoundError):
                    flasher.resolve_probe_rs()

    def test_resolve_probe_rs_prefers_cipd_over_path(self) -> None:
        """Verifies CIPD install dir takes precedence over PATH."""
        with tempfile.TemporaryDirectory() as tmp:
            cipd_bin_dir = Path(tmp) / 'bin'
            cipd_bin_dir.mkdir()
            expected_cipd = str(cipd_bin_dir / 'probe-rs')

            def fake_which(cmd: str, path: str | None = None) -> str | None:
                self.assertEqual(cmd, 'probe-rs')
                if path == str(cipd_bin_dir):
                    return expected_cipd
                return '/usr/bin/probe-rs'

            with (
                mock.patch.object(_runfiles, 'runfiles', None),
                mock.patch.object(
                    flasher.shutil, 'which', side_effect=fake_which
                ),
                mock.patch.dict(
                    os.environ, {'PW_PROBE_RS_CIPD_INSTALL_DIR': tmp}
                ),
            ):
                self.assertEqual(flasher.resolve_probe_rs(), expected_cipd)

    def test_resolve_probe_rs_falls_back_to_path_when_cipd_missing(
        self,
    ) -> None:
        """Verifies resolve_probe_rs falls back to PATH if CIPD lacks binary."""
        with tempfile.TemporaryDirectory() as tmp:
            with (
                mock.patch.object(_runfiles, 'runfiles', None),
                mock.patch.object(
                    flasher.shutil,
                    'which',
                    side_effect=lambda cmd, path=None: (
                        None if path is not None else '/usr/bin/probe-rs'
                    ),
                ),
                mock.patch.dict(
                    os.environ, {'PW_PROBE_RS_CIPD_INSTALL_DIR': tmp}
                ),
            ):
                self.assertEqual(
                    flasher.resolve_probe_rs(), '/usr/bin/probe-rs'
                )

    def test_resolve_binary_path_resolves_via_build_working_directory(
        self,
    ) -> None:
        """Verifies relative path resolves under BUILD_WORKING_DIRECTORY."""
        with _workspace_and_cwd() as (ws_dir, _cwd_dir):
            elf = ws_dir / 'sub' / 'firmware.elf'
            elf.parent.mkdir(parents=True)
            elf.write_bytes(b'\x7fELF')
            self.assertEqual(
                flasher.resolve_binary_path(Path('sub') / 'firmware.elf'), elf
            )

    def test_resolve_binary_path_returns_missing_relative_path_unchanged(
        self,
    ) -> None:
        """Verifies nonexistent relative paths are returned unchanged."""
        with _workspace_and_cwd():
            missing = Path('sub') / 'nonexistent.elf'
            self.assertEqual(flasher.resolve_binary_path(missing), missing)

    def test_resolve_binary_path_prefers_cwd_file_over_workspace_dir(
        self,
    ) -> None:
        """Verifies cwd file wins over a workspace dir with the same name."""
        with _workspace_and_cwd() as (ws_dir, cwd_dir):
            (ws_dir / 'pkg' / 'app').mkdir(parents=True)
            cwd_app = cwd_dir / 'pkg' / 'app'
            cwd_app.parent.mkdir(parents=True)
            cwd_app.write_bytes(b'\x7fELF')
            self.assertEqual(
                flasher.resolve_binary_path(Path('pkg') / 'app'),
                Path('pkg') / 'app',
            )

    def test_resolve_binary_path_prefers_cwd_file_over_workspace_file(
        self,
    ) -> None:
        """Verifies cwd file beats a same-named workspace ELF."""
        with _workspace_and_cwd() as (ws_dir, cwd_dir):
            ws_shadow = ws_dir / 'pkg' / 'shadow.elf'
            ws_shadow.parent.mkdir(parents=True)
            ws_shadow.write_bytes(b'old')
            cwd_shadow = cwd_dir / 'pkg' / 'shadow.elf'
            cwd_shadow.parent.mkdir(parents=True)
            cwd_shadow.write_bytes(b'new')
            self.assertEqual(
                flasher.resolve_binary_path(Path('pkg') / 'shadow.elf'),
                Path('pkg') / 'shadow.elf',
            )

    def test_resolve_binary_path_ignores_workspace_only_directory(self) -> None:
        """Verifies a directory in BUILD_WORKING_DIRECTORY is not returned."""
        with _workspace_and_cwd() as (ws_dir, _cwd_dir):
            (ws_dir / 'only_dir').mkdir()
            self.assertEqual(
                flasher.resolve_binary_path(Path('only_dir')), Path('only_dir')
            )


class FlashAndResetTest(unittest.TestCase):
    """Tests probe-rs download, reset, and flash error handling."""

    def test_flash_downloads_then_resets(self) -> None:
        """Verifies flash() invokes probe-rs download followed by reset."""
        with tempfile.TemporaryDirectory() as tmp:
            elf = Path(tmp) / 'firmware.elf'
            elf.write_bytes(b'\x7fELF')
            ok_proc = mock.Mock(returncode=0, stdout=b'')
            with (
                mock.patch.object(
                    flasher, 'resolve_probe_rs', return_value='/cipd/probe-rs'
                ),
                mock.patch.object(
                    flasher.subprocess, 'run', return_value=ok_proc
                ) as run_mock,
            ):
                self.assertTrue(flasher.flash(elf, _TEST_BOARD, _TEST_CONFIG))
                self.assertEqual(run_mock.call_count, 2)
                self.assertEqual(
                    run_mock.call_args_list[0].args[0],
                    [
                        '/cipd/probe-rs',
                        'download',
                        '--probe',
                        '0451:bef3:MG350001',
                        '--chip',
                        'MSPM0G3507',
                        '--protocol',
                        'swd',
                        '--connect-under-reset',
                        str(elf),
                    ],
                )
                self.assertEqual(
                    run_mock.call_args_list[1].args[0],
                    [
                        '/cipd/probe-rs',
                        'reset',
                        '--probe',
                        '0451:bef3:MG350001',
                        '--chip',
                        'MSPM0G3507',
                        '--protocol',
                        'swd',
                        '--connect-under-reset',
                    ],
                )

    def test_flash_short_circuits_when_download_fails(self) -> None:
        """Verifies flash() skips reset when download returns non-zero."""
        with tempfile.TemporaryDirectory() as tmp:
            elf = Path(tmp) / 'firmware.elf'
            elf.write_bytes(b'\x7fELF')
            fail_proc = mock.Mock(returncode=1, stdout=b'SWD error')
            with (
                mock.patch.object(
                    flasher, 'resolve_probe_rs', return_value='/cipd/probe-rs'
                ),
                mock.patch.object(
                    flasher.subprocess, 'run', return_value=fail_proc
                ) as run_mock,
            ):
                self.assertFalse(flasher.flash(elf, _TEST_BOARD, _TEST_CONFIG))
                run_mock.assert_called_once()

    def test_download_binary_fails_when_file_missing(self) -> None:
        """Verifies download_binary() returns False for a nonexistent ELF."""
        with tempfile.TemporaryDirectory() as tmp:
            self.assertFalse(
                flasher.download_binary(
                    Path(tmp) / 'does_not_exist.elf', _TEST_BOARD, _TEST_CONFIG
                )
            )

    def test_reset_board_fails_when_probe_rs_not_found(self) -> None:
        """Verifies reset_board() returns False when probe-rs is absent."""
        with mock.patch.object(flasher, 'resolve_probe_rs', return_value=None):
            self.assertFalse(flasher.reset_board(_TEST_BOARD, _TEST_CONFIG))

    def test_reset_board_fails_when_runfile_missing(self) -> None:
        """Verifies reset_board() catches FileNotFoundError from runfiles."""
        with mock.patch.object(
            flasher,
            'resolve_probe_rs',
            side_effect=FileNotFoundError('missing runfile'),
        ):
            self.assertFalse(flasher.reset_board(_TEST_BOARD, _TEST_CONFIG))

    def test_reset_board_fails_on_timeout(self) -> None:
        """Verifies reset_board() catches subprocess.TimeoutExpired."""
        with (
            mock.patch.object(
                flasher, 'resolve_probe_rs', return_value='/cipd/probe-rs'
            ),
            mock.patch.object(
                flasher.subprocess,
                'run',
                side_effect=subprocess.TimeoutExpired(
                    cmd=['/cipd/probe-rs'], timeout=1.0
                ),
            ),
        ):
            self.assertFalse(flasher.reset_board(_TEST_BOARD, _TEST_CONFIG))

    def test_reset_board_fails_on_oserror(self) -> None:
        """Verifies reset_board() catches OSError from subprocess.run."""
        with (
            mock.patch.object(
                flasher, 'resolve_probe_rs', return_value='/cipd/probe-rs'
            ),
            mock.patch.object(
                flasher.subprocess,
                'run',
                side_effect=OSError('permission denied'),
            ),
        ):
            self.assertFalse(flasher.reset_board(_TEST_BOARD, _TEST_CONFIG))

    def test_reset_board_fails_on_invalid_serial(self) -> None:
        """Verifies reset_board() rejects an invalid BoardInfo serial number."""
        bad_board = BoardInfo(
            dev_name='/dev/ttyACM0',
            serial_number='MG35:bad',
            vendor_id=0x0451,
            product_id=0xBEF3,
        )
        self.assertFalse(flasher.reset_board(bad_board, _TEST_CONFIG))


class UnitTestServerAndClientTest(unittest.TestCase):
    """Tests unit test server config generation and client forwarding."""

    def test_write_server_config_deterministically(self) -> None:
        """Verifies write_server_config omits --xds-serial when None."""
        fake_boards = [
            BoardInfo('/dev/ttyACM0', 'SN001', 0x0451, 0xBEF3),
            BoardInfo('/dev/ttyACM1', None, 0x0451, 0xBEF3),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            cfg_path = Path(tmp) / 'server.cfg'
            with (
                mock.patch.object(_runfiles, 'runfiles', None),
                mock.patch.object(
                    unit_test_server.shutil,
                    'which',
                    return_value='/usr/bin/example_unit_test_runner',
                ),
                mock.patch.object(
                    device_detector, 'detect_boards', return_value=fake_boards
                ),
            ):
                unit_test_server.write_server_config(cfg_path, _TEST_CONFIG)
            contents = cfg_path.read_text(encoding='utf-8')
            self.assertEqual(contents.count('runner {'), 2)
            self.assertEqual(contents.count('--xds-serial'), 1)
            self.assertIn('command: "example_unit_test_runner"', contents)
            self.assertIn('args: "/dev/ttyACM0"', contents)
            self.assertIn('args: "SN001"', contents)
            self.assertIn('args: "/dev/ttyACM1"', contents)

    def test_resolve_runner_command_uses_fallback_script_when_not_on_path(
        self,
    ) -> None:
        """Verifies runner falls back to sys.executable + fallback_script."""
        with tempfile.TemporaryDirectory() as tmp:
            fallback = Path(tmp) / 'unit_test_runner.py'
            fallback.write_text('#!/usr/bin/env python3\n', encoding='utf-8')
            with (
                mock.patch.object(_runfiles, 'runfiles', None),
                mock.patch.object(
                    unit_test_server.shutil, 'which', return_value=None
                ),
            ):
                cmd, prefix = unit_test_server.resolve_runner_command(
                    _TEST_CONFIG, fallback_script=fallback
                )
            self.assertEqual(cmd, sys.executable)
            self.assertEqual(prefix, [str(fallback.resolve())])

    def test_resolve_runner_command_raises_on_missing_runfile_binary(
        self,
    ) -> None:
        """Verifies broken Bazel runner runfile raises FileNotFoundError."""
        with tempfile.TemporaryDirectory() as tmp:
            fallback = Path(tmp) / 'unit_test_runner.py'
            missing_rf = mock.Mock()
            missing_rf.Rlocation.return_value = str(Path(tmp) / 'no-such-bin')
            missing_runfiles = mock.Mock()
            missing_runfiles.Create.return_value = missing_rf
            fake_mod = mock.Mock(RLOCATION=('example/unit_test_runner', ''))
            with (
                mock.patch.object(_runfiles, 'runfiles', missing_runfiles),
                mock.patch.object(
                    _runfiles.importlib, 'import_module', return_value=fake_mod
                ),
            ):
                with self.assertRaises(FileNotFoundError):
                    unit_test_server.resolve_runner_command(
                        _TEST_CONFIG, fallback_script=fallback
                    )

    def test_write_server_config_exits_when_no_boards_detected(self) -> None:
        """Verifies write_server_config exits non-zero when no board exists."""
        with tempfile.TemporaryDirectory() as tmp:
            cfg_path = Path(tmp) / 'server.cfg'
            with (
                mock.patch.object(_runfiles, 'runfiles', None),
                mock.patch.object(
                    unit_test_server.shutil,
                    'which',
                    return_value='/usr/bin/example_unit_test_runner',
                ),
                mock.patch.object(
                    device_detector, 'detect_boards', return_value=[]
                ),
            ):
                with self.assertRaises(SystemExit) as ctx:
                    unit_test_server.write_server_config(cfg_path, _TEST_CONFIG)
            self.assertEqual(ctx.exception.code, 1)

    def test_launch_client_forwards_bazel_server_suggestion(self) -> None:
        """Verifies launch_client passes config suggestion to target runner."""
        with mock.patch.object(
            unit_test_client.target_runner_client,
            'launch_client',
            return_value=0,
        ) as launch_mock:
            rc = unit_test_client.launch_client(
                'status_test.elf', 34175, _TEST_CONFIG
            )
        self.assertEqual(rc, 0)
        launch_mock.assert_called_once_with(
            binary='status_test.elf',
            server_port=34175,
            server_suggestion=_TEST_CONFIG.bazel_server_command,
        )

    def test_launch_client_accepts_path_binary(self) -> None:
        """Verifies launch_client accepts Path binaries."""
        binary = Path('status_test.elf')
        with mock.patch.object(
            unit_test_client.target_runner_client,
            'launch_client',
            return_value=0,
        ) as launch_mock:
            rc = unit_test_client.launch_client(binary, 34175, _TEST_CONFIG)
        self.assertEqual(rc, 0)
        launch_mock.assert_called_once_with(
            binary=binary,
            server_port=34175,
            server_suggestion=_TEST_CONFIG.bazel_server_command,
        )


class UnitTestRunnerTest(unittest.TestCase):
    """Tests run_device_test integration with flasher and serial_test_runner."""

    def test_run_device_test_passes_and_resets_on_port_ready(self) -> None:
        """Verifies run_device_test resets via on_port_ready and passes."""
        board = BoardInfo('/dev/ttyACM0', 'SER_A', 0x0451, 0xBEF3)
        pass_output = (
            b'[==========] Running all tests.\n'
            b'[       OK ] Suite.Case\n'
            b'[==========] Done running all tests.\n'
        )

        def fake_trigger_pass(
            *,
            port: str,
            baud_rate: int,
            test_timeout: float,
            trigger_data: bytes | None,
            on_port_ready: Callable[[], bool],
        ) -> bytes:
            self.assertEqual(port, '/dev/ttyACM0')
            self.assertEqual(baud_rate, _TEST_CONFIG.default_baud)
            self.assertEqual(test_timeout, _TEST_CONFIG.default_test_timeout_s)
            self.assertIsNone(trigger_data)
            self.assertTrue(on_port_ready())
            return pass_output

        with (
            mock.patch.object(flasher, 'select_board', return_value=board),
            mock.patch.object(flasher, 'download_binary', return_value=True),
            mock.patch.object(
                flasher, 'reset_board', return_value=True
            ) as reset_mock,
            mock.patch.object(
                unit_test_runner.serial_test_runner,
                'trigger_test_run',
                side_effect=fake_trigger_pass,
            ),
        ):
            self.assertTrue(
                unit_test_runner.run_device_test(
                    _TEST_CONFIG, Path('status_test.elf')
                )
            )
        reset_mock.assert_called_once_with(
            board, _TEST_CONFIG, chip=_TEST_CONFIG.default_chip
        )

    def test_run_device_test_fails_on_failed_output(self) -> None:
        """Verifies run_device_test returns False when output reports FAILED."""
        board = BoardInfo('/dev/ttyACM0', 'SER_A', 0x0451, 0xBEF3)
        fail_output = (
            b'[==========] Running all tests.\n'
            b'[  FAILED  ] Suite.Broken\n'
            b'[==========] Done running all tests.\n'
        )
        with (
            mock.patch.object(flasher, 'select_board', return_value=board),
            mock.patch.object(flasher, 'download_binary', return_value=True),
            mock.patch.object(
                unit_test_runner.serial_test_runner,
                'trigger_test_run',
                return_value=fail_output,
            ),
        ):
            self.assertFalse(
                unit_test_runner.run_device_test(
                    _TEST_CONFIG, Path('status_test.elf')
                )
            )

    def test_run_device_test_fails_without_serial_port(self) -> None:
        """Verifies run_device_test aborts before download if dev_name empty."""
        no_port_board = BoardInfo('', 'SER_A', 0x0451, 0xBEF3)
        with (
            mock.patch.object(
                flasher, 'select_board', return_value=no_port_board
            ),
            mock.patch.object(flasher, 'download_binary') as dl_mock,
        ):
            self.assertFalse(
                unit_test_runner.run_device_test(
                    _TEST_CONFIG, Path('status_test.elf')
                )
            )
            dl_mock.assert_not_called()

    def test_run_device_test_skips_serial_when_download_fails(self) -> None:
        """Verifies run_device_test does not open serial when download fails."""
        board = BoardInfo('/dev/ttyACM0', 'SER_A', 0x0451, 0xBEF3)
        with (
            mock.patch.object(flasher, 'select_board', return_value=board),
            mock.patch.object(flasher, 'download_binary', return_value=False),
            mock.patch.object(
                unit_test_runner.serial_test_runner, 'trigger_test_run'
            ) as trigger_mock,
        ):
            self.assertFalse(
                unit_test_runner.run_device_test(
                    _TEST_CONFIG, Path('status_test.elf')
                )
            )
            trigger_mock.assert_not_called()

    def test_run_device_test_fails_on_serial_testing_failure(self) -> None:
        """Verifies run_device_test returns False on serial TestingFailure."""
        board = BoardInfo('/dev/ttyACM0', 'SER_A', 0x0451, 0xBEF3)
        with (
            mock.patch.object(flasher, 'select_board', return_value=board),
            mock.patch.object(flasher, 'download_binary', return_value=True),
            mock.patch.object(
                unit_test_runner.serial_test_runner,
                'trigger_test_run',
                side_effect=serial_test_runner.TestingFailure('timed out'),
            ),
        ):
            self.assertFalse(
                unit_test_runner.run_device_test(
                    _TEST_CONFIG, Path('status_test.elf')
                )
            )


if __name__ == '__main__':
    unittest.main()
