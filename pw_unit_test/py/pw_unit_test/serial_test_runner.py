#!/usr/bin/env python3
# Copyright 2023 The Pigweed Authors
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
"""Facilitates automating unit tests on devices with serial ports.

This library assumes that the on-device test runner emits the test results as
plain text over a serial port, and that tests are triggered either by sending
bytes (``DEFAULT_TEST_START_CHARACTER``) over the serial port or by invoking an
``on_port_ready`` callback (such as resetting the target via a debug probe)
after the serial port is open and flushed.
"""

from __future__ import annotations

import abc
from collections.abc import Callable
import logging
from pathlib import Path
import time

import serial  # type: ignore[import-untyped]


_LOG = logging.getLogger('serial_test_runner')

# Verification of test pass/failure depends on these strings. If the formatting
# or output of the simple_printing_event_handler changes, this may need to be
# updated.
_TESTS_STARTING_STRING = b'[==========] Running all tests.'
_TESTS_DONE_STRING = b'[==========] Done running all tests.'
_TEST_FAILURE_STRING = b'[  FAILED  ]'

# Character used to trigger test start.
DEFAULT_TEST_START_CHARACTER = ' '.encode('utf-8')
# Per-line read timeout balancing timely deadline checks against serial wakeups
# when tests sleep or emit slow output.
DEFAULT_READ_TIMEOUT_S = 0.25
# Quiet period after the completion banner to drain trailing summary lines
# (e.g. [  PASSED  ] / [  FAILED  ] counts from RunAllTestsEnd).
DEFAULT_POST_DONE_SETTLE_S = 0.05


class FlashingFailure(Exception):
    """A simple exception to be raised when flashing fails."""


class TestingFailure(Exception):
    """A simple exception to be raised when a testing step fails."""


class DeviceNotFound(Exception):
    """A simple exception to be raised when unable to connect to a device."""


class SerialTestingDevice(abc.ABC):
    """A device that supports automated testing via parsing serial output."""

    @abc.abstractmethod
    def load_binary(self, binary: Path) -> bool:
        """Flashes the specified binary to this device.

        Raises:
          DeviceNotFound: This device is no longer available.
          FlashingFailure: The binary could not be flashed.

        Returns:
          True if the binary was loaded successfully.
        """

    @abc.abstractmethod
    def serial_port(self) -> str:
        """Returns the name of the com port this device is enumerated on.

        Raises:
          DeviceNotFound: This device is no longer available.
        """

    @abc.abstractmethod
    def baud_rate(self) -> int:
        """Returns the baud rate to use when connecting to this device.

        Raises:
          DeviceNotFound: This device is no longer available.
        """


def _log_subprocess_output(
    level: int, output: bytes, logger: logging.Logger
) -> None:
    """Logs subprocess output line-by-line."""

    lines = output.decode('utf-8', errors='replace').splitlines()
    for line in lines:
        logger.log(level, line)


def trigger_test_run(
    port: str,
    baud_rate: int,
    test_timeout: float,
    trigger_data: bytes | None = DEFAULT_TEST_START_CHARACTER,
    *,
    on_port_ready: Callable[[], bool] | None = None,
    read_timeout_s: float = DEFAULT_READ_TIMEOUT_S,
    post_done_settle_s: float = DEFAULT_POST_DONE_SETTLE_S,
) -> bytes:
    """Triggers a test run and returns captured test results.

    Opens ``port`` before starting execution so early boot output is not lost.
    If ``on_port_ready`` is provided, it is invoked after flushing the serial
    input buffer (for example, to issue a hardware reset via a debug probe). If
    ``trigger_data`` is non-empty, it is written to the serial port after
    flushing (and after ``on_port_ready`` if both are provided).

    Lines are read until ``test_timeout`` elapses or a completion banner appears
    after the most recent start banner followed by ``post_done_settle_s``
    seconds of silence, preventing stale pre-reset completion banners from
    terminating capture early.

    Args:
      port: Serial device path or port name to open.
      baud_rate: Serial baud rate in bits per second.
      test_timeout: Total wall-clock timeout in seconds to wait for test output
        to complete. Must be positive.
      trigger_data: Optional bytes written to the serial port to trigger test
        execution. Defaults to ``DEFAULT_TEST_START_CHARACTER`` even when
        ``on_port_ready`` is supplied; pass ``None`` or ``b''`` for reset-only
        triggers.
      on_port_ready: Optional callback invoked once ``port`` is open and its
        input buffer has been flushed. Returning ``False`` aborts the run and
        raises :py:exc:`TestingFailure`.
      read_timeout_s: Per-read serial timeout in seconds while waiting for
        output. Must be positive.
      post_done_settle_s: Seconds of serial silence required after the
        completion banner (and any trailing summary lines) before returning.
        Must be non-negative.

    Returns:
      Captured serial output with ``\\r`` bytes removed. If a test start banner
      was observed, any bytes preceding the most recent start banner are
      trimmed. If ``test_timeout`` expires after some output was captured, the
      partial output is returned rather than raising.

    Raises:
      ValueError: If ``test_timeout <= 0``, ``read_timeout_s <= 0``, or
        ``post_done_settle_s < 0``.
      TestingFailure: If the serial port fails to open, ``on_port_ready``
        returns ``False``, or no non-``\\r`` output is received before
        ``test_timeout``.
    """
    if test_timeout <= 0:
        raise ValueError(f'test_timeout must be positive, got {test_timeout}')
    if read_timeout_s <= 0:
        raise ValueError(
            f'read_timeout_s must be positive, got {read_timeout_s}'
        )
    if post_done_settle_s < 0:
        raise ValueError(
            f'post_done_settle_s must be non-negative, got {post_done_settle_s}'
        )

    serial_data = bytearray()
    last_start = -1
    last_done = -1
    start_overlap = len(_TESTS_STARTING_STRING) - 1
    done_overlap = len(_TESTS_DONE_STRING) - 1

    with serial.Serial(
        baudrate=baud_rate, port=port, timeout=read_timeout_s
    ) as device:
        if not device.is_open:
            raise TestingFailure('Failed to open device')

        device.reset_input_buffer()
        if on_port_ready is not None and not on_port_ready():
            raise TestingFailure('Failed to trigger target test run')
        if trigger_data:
            device.write(trigger_data)

        deadline = time.monotonic() + test_timeout
        last_post_done_at: float | None = None
        current_timeout = read_timeout_s
        settle_timeout = min(read_timeout_s, post_done_settle_s)
        while time.monotonic() < deadline:
            line = device.readline()
            cleaned_line = line.replace(b'\r', b'') if line else b''
            if cleaned_line:
                prev_len = len(serial_data)
                serial_data.extend(cleaned_line)
                start_idx = serial_data.rfind(
                    _TESTS_STARTING_STRING, max(0, prev_len - start_overlap)
                )
                if start_idx != -1:
                    last_start = start_idx
                done_idx = serial_data.rfind(
                    _TESTS_DONE_STRING, max(0, prev_len - done_overlap)
                )
                if done_idx != -1:
                    last_done = done_idx

                if last_start != -1 and last_done > last_start:
                    last_post_done_at = time.monotonic()
                    if post_done_settle_s == 0:
                        break
                    if current_timeout != settle_timeout:
                        device.timeout = settle_timeout
                        current_timeout = settle_timeout
                elif last_post_done_at is not None:
                    last_post_done_at = None
                    if current_timeout != read_timeout_s:
                        device.timeout = read_timeout_s
                        current_timeout = read_timeout_s
            elif last_post_done_at is not None and (
                time.monotonic() - last_post_done_at >= post_done_settle_s
            ):
                break

    if not serial_data:
        raise TestingFailure('Device not producing output')

    # Trim to the most recent test run.
    return bytes(serial_data if last_start == -1 else serial_data[last_start:])


def handle_test_results(
    test_output: bytes, logger: logging.Logger = _LOG
) -> None:
    """Parses test output to determine whether tests passed or failed.

    Raises:
      TestingFailure: If any tests fail or if test results are incomplete.
    """
    normalized = test_output.replace(b'\r', b'')
    last_start = normalized.rfind(_TESTS_STARTING_STRING)
    if last_start == -1:
        _log_subprocess_output(logging.INFO, normalized, logger)
        raise TestingFailure('Failed to find test start')

    latest_run = normalized[last_start:]
    if latest_run.rfind(_TESTS_DONE_STRING) == -1:
        _log_subprocess_output(logging.INFO, latest_run, logger)
        raise TestingFailure('Tests did not complete')

    if latest_run.rfind(_TEST_FAILURE_STRING) != -1:
        _log_subprocess_output(logging.INFO, latest_run, logger)
        raise TestingFailure('Test suite had one or more failures')

    _log_subprocess_output(logging.DEBUG, latest_run, logger)

    logger.info('Test passed!')


def run_device_test(
    device: SerialTestingDevice,
    binary: Path,
    test_timeout: float,
    logger: logging.Logger = _LOG,
) -> bool:
    """Runs tests on a device.

    When a unit test run fails, results are logged as an error.

    Args:
      device: The device to run tests on.
      binary: The binary containing tests to flash on the device.
      test_timeout: Maximum seconds to wait for test output to complete.
      logger: Logger used for status and failure reporting.

    Returns:
      True if all tests passed.
    """

    logger.info('Flashing binary to device')
    device.load_binary(binary)
    try:
        logger.info('Running test')
        test_output = trigger_test_run(
            device.serial_port(), device.baud_rate(), test_timeout
        )
        handle_test_results(test_output, logger)
    except TestingFailure as err:
        logger.error(err)
        return False

    return True
