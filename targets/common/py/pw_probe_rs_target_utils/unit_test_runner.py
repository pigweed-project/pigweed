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
"""Flashes and runs pw_unit_test binaries on probe-rs targets."""

from __future__ import annotations

import argparse
from collections.abc import Sequence
import logging
from pathlib import Path

import pw_cli.log
from pw_unit_test import serial_test_runner

from pw_probe_rs_target_utils import flasher
from pw_probe_rs_target_utils.config import ProbeRsTargetConfig

_LOG = logging.getLogger(__name__)
# Suppress duplicate output and pass-status logging inside
# serial_test_runner.handle_test_results() because run_device_test() prints the
# captured test output directly to stdout and logs its own pass/failure status.
_SILENT_LOG = logging.getLogger(f'{__name__}.silent')
_SILENT_LOG.addHandler(logging.NullHandler())
_SILENT_LOG.propagate = False


def create_runner_parser(
    config: ProbeRsTargetConfig,
    description: str | None = None,
) -> argparse.ArgumentParser:
    """Creates argument parser for a probe-rs unit test runner."""
    parser = argparse.ArgumentParser(description=description or __doc__)
    parser.add_argument('binary', type=Path, help='Target test ELF binary')
    parser.add_argument(
        '--chip',
        default=config.default_chip,
        help='Target chip name for probe-rs',
    )
    parser.add_argument(
        config.serial_flag,
        dest=config.serial_dest,
        default=None,
        help=f'{config.probe_name} USB serial number',
    )
    parser.add_argument(
        '--port',
        default=None,
        help=config.uart_port_help,
    )
    parser.add_argument(
        '--baud',
        type=int,
        default=config.default_baud,
        help='Serial baud rate for debug console',
    )
    parser.add_argument(
        '--test-timeout',
        type=float,
        default=config.default_test_timeout_s,
        help='Maximum seconds to wait for test output',
    )
    parser.add_argument(
        '--verbose',
        '-v',
        action='store_true',
        help='Enable debug logging',
    )
    return parser


def run_device_test(
    config: ProbeRsTargetConfig,
    binary: Path,
    baud: int | None = None,
    test_timeout: float | None = None,
    chip: str | None = None,
    serial_number: str | None = None,
    port: str | None = None,
) -> bool:
    """Flashes `binary`, captures serial output, and verifies test results."""
    board = flasher.select_board(config, serial_number=serial_number, port=port)
    if not board.dev_name:
        _LOG.error('No serial port found for board %s', board.probe_selector())
        return False

    target_chip = chip or config.default_chip
    _LOG.info('Downloading %s to %s', binary, board.probe_selector())
    if not flasher.download_binary(binary, board, config, chip=target_chip):
        return False

    try:
        output = serial_test_runner.trigger_test_run(
            port=board.dev_name,
            baud_rate=baud if baud is not None else config.default_baud,
            test_timeout=(
                test_timeout
                if test_timeout is not None
                else config.default_test_timeout_s
            ),
            trigger_data=None,
            on_port_ready=lambda: flasher.reset_board(
                board, config, chip=target_chip
            ),
        )
    except serial_test_runner.TestingFailure as err:
        _LOG.error('%s', err)
        return False

    decoded = output.decode('utf-8', errors='replace')
    if decoded:
        print(decoded, end='' if decoded.endswith('\n') else '\n', flush=True)

    try:
        serial_test_runner.handle_test_results(output, logger=_SILENT_LOG)
    except serial_test_runner.TestingFailure as err:
        _LOG.error('%s', err)
        return False

    _LOG.info('All on-device unit tests passed!')
    return True


def runner_main(
    config: ProbeRsTargetConfig,
    description: str | None = None,
    argv: Sequence[str] | None = None,
) -> int:
    """CLI entry point for a probe-rs target unit test runner."""
    args = create_runner_parser(config, description=description).parse_args(
        argv
    )
    pw_cli.log.install(level=logging.DEBUG if args.verbose else logging.INFO)
    try:
        passed = run_device_test(
            config=config,
            binary=args.binary,
            baud=args.baud,
            test_timeout=args.test_timeout,
            chip=args.chip,
            serial_number=getattr(args, config.serial_dest),
            port=args.port,
        )
    except Exception as exc:  # pylint: disable=broad-exception-caught
        _LOG.error('Unit test run failed: %s', exc)
        return 1
    return 0 if passed else 1
