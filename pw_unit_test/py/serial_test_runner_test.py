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
"""Unit tests for pw_unit_test.serial_test_runner."""

from __future__ import annotations

from collections.abc import Callable, Sequence
import logging
from pathlib import Path
import unittest
from unittest import mock

from pw_unit_test import serial_test_runner


def _make_fake_serial(
    lines: Sequence[bytes] = (),
    *,
    is_open: bool = True,
) -> mock.MagicMock:
    """Creates a mock serial.Serial context manager yielding `lines`."""
    fake_ser = mock.MagicMock()
    fake_ser.__enter__.return_value = fake_ser
    fake_ser.is_open = is_open
    fake_ser.readline.side_effect = list(lines)
    return fake_ser


def _make_clock(step: float = 0.1) -> Callable[[], float]:
    """Creates a monotonically advancing fake clock."""
    now = 0.0

    def _monotonic() -> float:
        nonlocal now
        current = now
        now += step
        return current

    return _monotonic


class _TrackingSerial:
    """Minimal serial context manager recording timeout transitions."""

    def __init__(self, lines: Sequence[bytes], timeout: float) -> None:
        self.is_open = True
        self.timeout_history: list[float] = []
        self._lines = iter(lines)
        self._timeout = timeout
        self._flushed = False

    @property
    def timeout(self) -> float:
        return self._timeout

    @timeout.setter
    def timeout(self, value: float) -> None:
        self._timeout = value
        self.timeout_history.append(value)

    def __enter__(self) -> _TrackingSerial:
        return self

    def __exit__(self, *_args: object) -> None:
        self.is_open = False

    def reset_input_buffer(self) -> None:
        self._flushed = True

    def readline(self) -> bytes:
        return next(self._lines, b'')


class SerialTestRunnerTest(unittest.TestCase):
    """Tests serial capture and banner parsing in serial_test_runner."""

    def test_trigger_test_run_captures_clean_pass_with_callback(self) -> None:
        """Verifies reset-triggered capture and flush/callback ordering."""
        events: list[str] = []
        fake_ser = _make_fake_serial(
            [
                b'boot noise\r\n',
                b'[==========] Running all tests.\r\n',
                b'[       OK ] Suite.Case\r\n',
                b'[==========] Done running all tests.\r\n',
                b'[  PASSED  ] 1 test(s).\r\n',
                b'',
            ]
        )
        fake_ser.reset_input_buffer.side_effect = lambda: events.append('flush')
        fake_ser.write.side_effect = lambda data: events.append(
            f'write:{data!r}'
        )

        def _on_ready() -> bool:
            events.append('callback')
            return True

        with (
            mock.patch.object(
                serial_test_runner.serial, 'Serial', return_value=fake_ser
            ),
            mock.patch.object(
                serial_test_runner.time,
                'monotonic',
                side_effect=_make_clock(0.1),
            ),
        ):
            output = serial_test_runner.trigger_test_run(
                port='/dev/ttyACM0',
                baud_rate=115200,
                test_timeout=5.0,
                trigger_data=None,
                on_port_ready=_on_ready,
            )

        self.assertEqual(events, ['flush', 'callback'])
        fake_ser.write.assert_not_called()
        self.assertTrue(output.startswith(b'[==========] Running all tests.\n'))
        self.assertIn(b'[  PASSED  ] 1 test(s).\n', output)
        self.assertNotIn(b'boot noise', output)
        self.assertNotIn(b'\r', output)
        serial_test_runner.handle_test_results(output)

    def test_trigger_test_run_orders_flush_callback_and_write(self) -> None:
        """Verifies flush -> on_port_ready -> write ordering when both set."""
        events: list[str] = []
        fake_ser = _make_fake_serial(
            [
                b'[==========] Running all tests.\r\n',
                b'[==========] Done running all tests.\r\n',
                b'',
            ]
        )
        fake_ser.reset_input_buffer.side_effect = lambda: events.append('flush')
        fake_ser.write.side_effect = lambda _data: events.append('write')

        def _on_ready() -> bool:
            events.append('callback')
            return True

        with (
            mock.patch.object(
                serial_test_runner.serial, 'Serial', return_value=fake_ser
            ),
            mock.patch.object(
                serial_test_runner.time,
                'monotonic',
                side_effect=_make_clock(0.1),
            ),
        ):
            serial_test_runner.trigger_test_run(
                port='/dev/ttyACM0',
                baud_rate=115200,
                test_timeout=5.0,
                on_port_ready=_on_ready,
            )

        self.assertEqual(events, ['flush', 'callback', 'write'])

    def test_trigger_test_run_raises_when_callback_returns_false(self) -> None:
        """Verifies TestingFailure when on_port_ready returns False."""
        fake_ser = _make_fake_serial()
        with mock.patch.object(
            serial_test_runner.serial, 'Serial', return_value=fake_ser
        ):
            with self.assertRaisesRegex(
                serial_test_runner.TestingFailure,
                'Failed to trigger target test run',
            ):
                serial_test_runner.trigger_test_run(
                    port='/dev/ttyACM0',
                    baud_rate=115200,
                    test_timeout=1.0,
                    trigger_data=None,
                    on_port_ready=lambda: False,
                )
        fake_ser.write.assert_not_called()
        fake_ser.readline.assert_not_called()

    def test_trigger_test_run_raises_when_port_not_open(self) -> None:
        """Verifies TestingFailure when serial port fails to open."""
        fake_ser = _make_fake_serial(is_open=False)
        with mock.patch.object(
            serial_test_runner.serial, 'Serial', return_value=fake_ser
        ):
            with self.assertRaisesRegex(
                serial_test_runner.TestingFailure, 'Failed to open device'
            ):
                serial_test_runner.trigger_test_run(
                    port='/dev/ttyACM0',
                    baud_rate=115200,
                    test_timeout=1.0,
                )

    def test_trigger_test_run_validates_timeouts(self) -> None:
        """Verifies invalid timeout arguments raise ValueError."""
        with self.assertRaisesRegex(ValueError, 'test_timeout'):
            serial_test_runner.trigger_test_run('/dev/ttyACM0', 115200, 0.0)
        with self.assertRaisesRegex(ValueError, 'test_timeout'):
            serial_test_runner.trigger_test_run('/dev/ttyACM0', 115200, -1.0)
        with self.assertRaisesRegex(ValueError, 'read_timeout_s'):
            serial_test_runner.trigger_test_run(
                '/dev/ttyACM0', 115200, 1.0, read_timeout_s=0.0
            )
        with self.assertRaisesRegex(ValueError, 'post_done_settle_s'):
            serial_test_runner.trigger_test_run(
                '/dev/ttyACM0', 115200, 1.0, post_done_settle_s=-0.01
            )

    def test_trigger_test_run_writes_trigger_data_by_default(self) -> None:
        """Verifies default trigger_data is written when callback omitted."""
        fake_ser = _make_fake_serial(
            [
                b'[==========] Running all tests.\r\n',
                b'[==========] Done running all tests.\r\n',
                b'',
            ]
        )
        with (
            mock.patch.object(
                serial_test_runner.serial, 'Serial', return_value=fake_ser
            ),
            mock.patch.object(
                serial_test_runner.time,
                'monotonic',
                side_effect=_make_clock(0.1),
            ),
        ):
            output = serial_test_runner.trigger_test_run(
                port='/dev/ttyACM0', baud_rate=115200, test_timeout=2.0
            )
        fake_ser.write.assert_called_once_with(
            serial_test_runner.DEFAULT_TEST_START_CHARACTER
        )
        self.assertIn(b'[==========] Done running all tests.', output)
        serial_test_runner.handle_test_results(output)

    def test_post_done_settle_waits_for_silence_after_trailing_lines(
        self,
    ) -> None:
        """Verifies post_done_settle_s waits for silence after summary lines."""
        now = 0.0

        def _fake_monotonic() -> float:
            return now

        responses = iter(
            [
                (0.01, b'[==========] Running all tests.\r\n'),
                (0.01, b'[==========] Done running all tests.\r\n'),
                (0.02, b''),  # 0.02s silence < 0.05s settle.
                (0.02, b'[  PASSED  ] 1 test(s).\r\n'),  # Resets silence clock.
                (0.02, b''),  # 0.02s silence < 0.05s settle.
                (0.02, b''),  # 0.04s silence < 0.05s settle.
                (0.02, b'[  FAILED  ] 1 test(s).\r\n'),  # Trailing summary.
                (0.02, b''),  # 0.02s silence < 0.05s settle.
                (0.02, b''),  # 0.04s silence < 0.05s settle.
                (0.02, b''),  # 0.06s silence >= 0.05s -> break.
            ]
        )

        def _fake_readline() -> bytes:
            nonlocal now
            delta, data = next(responses)
            now += delta
            return data

        fake_ser = _make_fake_serial()
        fake_ser.readline.side_effect = _fake_readline

        with (
            mock.patch.object(
                serial_test_runner.serial, 'Serial', return_value=fake_ser
            ),
            mock.patch.object(
                serial_test_runner.time,
                'monotonic',
                side_effect=_fake_monotonic,
            ),
        ):
            output = serial_test_runner.trigger_test_run(
                port='/dev/ttyACM0',
                baud_rate=115200,
                test_timeout=5.0,
                trigger_data=None,
                read_timeout_s=0.02,
                post_done_settle_s=0.05,
            )

        self.assertEqual(fake_ser.readline.call_count, 10)
        self.assertIn(b'[  PASSED  ] 1 test(s).\n', output)
        self.assertIn(b'[  FAILED  ] 1 test(s).\n', output)

    def test_tightens_serial_timeout_after_done_and_restores_on_restart(
        self,
    ) -> None:
        """Verifies serial timeout shrinks to settle duration and restores."""
        fake_ser = _TrackingSerial(
            [
                b'[==========] Running all tests.\r\n',
                b'[==========] Done running all tests.\r\n',
                b'[==========] Running all tests.\r\n',
                b'[==========] Done running all tests.\r\n',
                b'',
            ],
            timeout=0.25,
        )

        with (
            mock.patch.object(
                serial_test_runner.serial, 'Serial', return_value=fake_ser
            ),
            mock.patch.object(
                serial_test_runner.time,
                'monotonic',
                side_effect=_make_clock(0.1),
            ),
        ):
            serial_test_runner.trigger_test_run(
                port='/dev/ttyACM0',
                baud_rate=115200,
                test_timeout=5.0,
                trigger_data=None,
                read_timeout_s=0.25,
                post_done_settle_s=0.05,
            )

        self.assertEqual(fake_ser.timeout_history, [0.05, 0.25, 0.05])

    def test_post_done_settle_zero_exits_immediately(self) -> None:
        """Verifies post_done_settle_s=0 returns as soon as done is seen."""
        fake_ser = _make_fake_serial(
            [
                b'[==========] Running all tests.\r\n',
                b'[==========] Done running all tests.\r\n',
                b'should not be read\r\n',
            ]
        )
        with (
            mock.patch.object(
                serial_test_runner.serial, 'Serial', return_value=fake_ser
            ),
            mock.patch.object(
                serial_test_runner.time,
                'monotonic',
                side_effect=_make_clock(0.1),
            ),
        ):
            output = serial_test_runner.trigger_test_run(
                port='/dev/ttyACM0',
                baud_rate=115200,
                test_timeout=5.0,
                trigger_data=None,
                post_done_settle_s=0.0,
            )
        self.assertEqual(fake_ser.readline.call_count, 2)
        self.assertNotIn(b'should not be read', output)

    def test_ignores_pre_reset_done_banner_across_sleep(self) -> None:
        """Verifies pre-reset done banner does not cut off post-reset run."""
        fake_ser = _make_fake_serial(
            [
                b'[==========] Running all tests.\r\n',
                b'[  FAILED  ] StalePreReset.Failure\r\n',
                b'[==========] Done running all tests.\r\n',
                b'[==========] Running all tests.\r\n',
                b'',  # Serial read timeout while post-reset test sleeps.
                b'[       OK ] PostReset.SleepTest\r\n',
                b'[==========] Done running all tests.\r\n',
                b'',
            ]
        )
        with (
            mock.patch.object(
                serial_test_runner.serial, 'Serial', return_value=fake_ser
            ),
            mock.patch.object(
                serial_test_runner.time,
                'monotonic',
                side_effect=_make_clock(0.1),
            ),
        ):
            output = serial_test_runner.trigger_test_run(
                port='/dev/ttyACM0',
                baud_rate=115200,
                test_timeout=5.0,
                trigger_data=None,
                on_port_ready=lambda: True,
            )

        self.assertEqual(fake_ser.readline.call_count, 8)
        self.assertNotIn(b'StalePreReset.Failure', output)
        serial_test_runner.handle_test_results(output)

    def test_ignores_lone_stale_done_banner_before_post_reset_run(self) -> None:
        """Verifies lone stale done banner without start does not exit early."""
        fake_ser = _make_fake_serial(
            [
                b'[==========] Done running all tests.\r\n',
                b'',  # Silence while board boots after reset.
                b'[==========] Running all tests.\r\n',
                b'[       OK ] PostReset.Case\r\n',
                b'[==========] Done running all tests.\r\n',
                b'',
            ]
        )
        with (
            mock.patch.object(
                serial_test_runner.serial, 'Serial', return_value=fake_ser
            ),
            mock.patch.object(
                serial_test_runner.time,
                'monotonic',
                side_effect=_make_clock(0.1),
            ),
        ):
            output = serial_test_runner.trigger_test_run(
                port='/dev/ttyACM0',
                baud_rate=115200,
                test_timeout=5.0,
                trigger_data=None,
                on_port_ready=lambda: True,
            )

        self.assertEqual(fake_ser.readline.call_count, 6)
        self.assertTrue(output.startswith(b'[==========] Running all tests.\n'))
        serial_test_runner.handle_test_results(output)

    def test_detects_banners_split_across_reads(self) -> None:
        """Verifies start/done banners split across readline timeouts work."""
        fake_ser = _make_fake_serial(
            [
                b'prefix ' * 20 + b'[==========] Run',
                b'ning all\r tests.\r\n',
                b'[       OK ] Split.Banner\r\n',
                b'[==========] Done ',
                b'running all tests.\r\n',
                b'',
            ]
        )
        with (
            mock.patch.object(
                serial_test_runner.serial, 'Serial', return_value=fake_ser
            ),
            mock.patch.object(
                serial_test_runner.time,
                'monotonic',
                side_effect=_make_clock(0.1),
            ),
        ):
            output = serial_test_runner.trigger_test_run(
                port='/dev/ttyACM0',
                baud_rate=115200,
                test_timeout=5.0,
                trigger_data=None,
            )

        self.assertTrue(output.startswith(b'[==========] Running all tests.\n'))
        serial_test_runner.handle_test_results(output)

    def test_trigger_test_run_rejects_empty_and_cr_only_output(self) -> None:
        """Verifies no output and CR-only noise both raise TestingFailure."""
        for lines in ([b'', b''], [b'\r', b'\r\r', b'']):
            fake_ser = _make_fake_serial(lines)
            with (
                mock.patch.object(
                    serial_test_runner.serial, 'Serial', return_value=fake_ser
                ),
                mock.patch.object(
                    serial_test_runner.time,
                    'monotonic',
                    side_effect=_make_clock(0.5),
                ),
            ):
                with self.assertRaisesRegex(
                    serial_test_runner.TestingFailure,
                    'Device not producing output',
                ):
                    serial_test_runner.trigger_test_run(
                        port='/dev/ttyACM0',
                        baud_rate=115200,
                        test_timeout=0.9,
                        trigger_data=None,
                    )

    def test_trigger_test_run_returns_partial_output_on_timeout(self) -> None:
        """Verifies partial captured bytes are returned on test_timeout."""
        fake_ser = _make_fake_serial(
            [
                b'boot\r\n',
                b'[==========] Running all tests.\r\n',
                b'[ RUN      ] Suite.Hung\r\n',
                b'',
                b'',
            ]
        )
        with (
            mock.patch.object(
                serial_test_runner.serial, 'Serial', return_value=fake_ser
            ),
            mock.patch.object(
                serial_test_runner.time,
                'monotonic',
                side_effect=_make_clock(0.5),
            ),
        ):
            output = serial_test_runner.trigger_test_run(
                port='/dev/ttyACM0',
                baud_rate=115200,
                test_timeout=1.6,
                trigger_data=None,
            )

        self.assertEqual(
            output,
            b'[==========] Running all tests.\n[ RUN      ] Suite.Hung\n',
        )

    def test_handle_test_results_failure_modes(self) -> None:
        """Verifies handle_test_results rejects missing banners and failures."""
        logger = mock.Mock(spec=logging.Logger)
        with self.assertRaisesRegex(
            serial_test_runner.TestingFailure, 'Failed to find test start'
        ):
            serial_test_runner.handle_test_results(
                b'HardFault_Handler\r\n'
                b'[==========] Done running all tests.\r\n',
                logger=logger,
            )
        logger.log.assert_any_call(logging.INFO, 'HardFault_Handler')

        with self.assertRaisesRegex(
            serial_test_runner.TestingFailure, 'Tests did not complete'
        ):
            serial_test_runner.handle_test_results(
                b'[==========] Running all tests.\n'
            )

        with self.assertRaisesRegex(
            serial_test_runner.TestingFailure,
            'Test suite had one or more failures',
        ):
            serial_test_runner.handle_test_results(
                b'[==========] Running all tests.\n'
                b'[  FAILED  ] Suite.Broken\n'
                b'[==========] Done running all tests.\n'
            )

    def test_handle_test_results_evaluates_only_latest_run(self) -> None:
        """Verifies stale pre-reset runs do not affect latest-run verdict."""
        # Stale failed run followed by clean pass with CRLF endings.
        serial_test_runner.handle_test_results(
            b'[==========] Running all tests.\r\n'
            b'[  FAILED  ] Stale.Failure\r\n'
            b'[==========] Done running all tests.\r\n'
            b'[==========] Running all tests.\r\n'
            b'[       OK ] Fresh.Pass\r\n'
            b'[==========] Done running all tests.\r\n'
        )

        # Stale completed run followed by incomplete run must fail.
        with self.assertRaisesRegex(
            serial_test_runner.TestingFailure, 'Tests did not complete'
        ):
            serial_test_runner.handle_test_results(
                b'[==========] Running all tests.\r\n'
                b'[==========] Done running all tests.\r\n'
                b'[==========] Running all tests.\r\n'
                b'[ RUN      ] Fresh.Incomplete\r\n'
            )

    def test_run_device_test_does_not_silently_pass_on_empty_output(
        self,
    ) -> None:
        """Verifies run_device_test returns False if output is empty."""
        device = mock.Mock(spec=serial_test_runner.SerialTestingDevice)
        device.serial_port.return_value = '/dev/ttyACM0'
        device.baud_rate.return_value = 115200
        with mock.patch.object(
            serial_test_runner, 'trigger_test_run', return_value=b''
        ):
            passed = serial_test_runner.run_device_test(
                device, Path('test.elf'), test_timeout=1.0
            )
        self.assertFalse(passed)


if __name__ == '__main__':
    unittest.main()
