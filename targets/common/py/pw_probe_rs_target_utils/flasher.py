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
"""Flashes and resets probe-rs targets."""

from __future__ import annotations

import argparse
from collections.abc import Sequence
import logging
import os
from pathlib import Path
import shutil
import subprocess

import pw_cli.log

from pw_probe_rs_target_utils import _runfiles, device_detector
from pw_probe_rs_target_utils.config import ProbeRsTargetConfig
from pw_probe_rs_target_utils.device_detector import BoardInfo

_LOG = logging.getLogger(__name__)
_PROBE_RS_RUNFILE_MODULE = 'pw_probe_rs_target_utils.probe_rs_runfile'


def resolve_probe_rs() -> str | None:
    """Resolves `probe-rs` from Bazel runfiles, CIPD, or `PATH`.

    Raises:
        FileNotFoundError: If running inside Bazel with the generated
            ``pw_probe_rs_target_utils.probe_rs_runfile`` module present, but
            the binary cannot be located on disk.
    """
    resolved = _runfiles.resolve_optional_runfile(_PROBE_RS_RUNFILE_MODULE)
    if resolved is not None:
        return resolved
    cipd_dir = os.environ.get('PW_PROBE_RS_CIPD_INSTALL_DIR')
    if cipd_dir:
        cipd_bin = shutil.which('probe-rs', path=str(Path(cipd_dir) / 'bin'))
        if cipd_bin is not None:
            return cipd_bin
    return shutil.which('probe-rs')


def validate_serial_number(
    serial_number: str | None,
    probe_name: str = 'probe',
) -> str | None:
    """Validates a USB probe serial number against safe ASCII characters."""
    if serial_number is None:
        return None
    if not device_detector.VALID_SERIAL_RE.fullmatch(serial_number):
        raise ValueError(
            f'Invalid {probe_name} serial number {serial_number!r}; '
            'expected only ASCII alphanumeric, underscore, or hyphen characters'
        )
    return serial_number


def resolve_binary_path(binary: Path) -> Path:
    """Resolves relative binary paths via cwd, then BUILD_WORKING_DIRECTORY."""
    if binary.is_absolute() or binary.is_file():
        return binary
    working_dir = os.environ.get('BUILD_WORKING_DIRECTORY')
    if working_dir:
        candidate = Path(working_dir) / binary
        if candidate.is_file():
            return candidate
    return binary


def parse_probe_selector(
    probe: str,
    serial_number: str | None = None,
    port: str | None = None,
    probe_name: str = 'probe',
) -> BoardInfo:
    """Parses a `<vid>:<pid>[:<serial>]` selector into a `BoardInfo`."""
    parts = probe.split(':', 2)
    if len(parts) < 2 or not parts[0] or not parts[1]:
        raise ValueError(
            f'Invalid probe selector {probe!r}; expected <vid>:<pid>[:<serial>]'
        )
    try:
        vid = int(parts[0], 16)
        pid = int(parts[1], 16)
    except ValueError as err:
        raise ValueError(
            f'Invalid hex VID/PID in probe selector {probe!r}; '
            'expected <vid>:<pid>[:<serial>]'
        ) from err
    if not (0 <= vid <= 0xFFFF and 0 <= pid <= 0xFFFF):
        raise ValueError(
            f'Out-of-range VID/PID in probe selector {probe!r}; '
            'expected 16-bit hex values'
        )
    validated_serial = validate_serial_number(
        serial_number, probe_name=probe_name
    )
    if len(parts) == 3:
        if not parts[2]:
            raise ValueError(
                f'Empty serial number in probe selector {probe!r}; '
                'expected <vid>:<pid>[:<serial>]'
            )
        serial_num: str | None = validate_serial_number(
            parts[2], probe_name=probe_name
        )
        if validated_serial is not None and validated_serial != serial_num:
            raise ValueError(
                f'Conflicting {probe_name} serial numbers: probe selector '
                f'{probe!r} specifies {serial_num!r}, but '
                f'{validated_serial!r} was also provided'
            )
    else:
        serial_num = validated_serial
    normalized_port = (
        device_detector.normalize_device_name(port) if port is not None else ''
    )
    return BoardInfo(
        dev_name=normalized_port,
        serial_number=serial_num,
        vendor_id=vid,
        product_id=pid,
    )


def select_board(
    config: ProbeRsTargetConfig,
    serial_number: str | None = None,
    port: str | None = None,
    probe: str | None = None,
) -> BoardInfo:
    """Selects an attached board matching optional filters."""
    normalized_port = (
        device_detector.normalize_device_name(port)
        if port is not None
        else None
    )
    validated_serial = validate_serial_number(
        serial_number, probe_name=config.probe_name
    )
    if probe is not None:
        return parse_probe_selector(
            probe=probe,
            serial_number=validated_serial,
            port=normalized_port,
            probe_name=config.probe_name,
        )

    boards = device_detector.detect_boards(config)
    serial_match: BoardInfo | None = None
    for board in boards:
        if validated_serial and board.serial_number != validated_serial:
            continue
        if validated_serial and serial_match is None:
            serial_match = board
        if normalized_port and board.dev_name != normalized_port:
            continue
        return board

    if validated_serial:
        return BoardInfo(
            dev_name=normalized_port or '',
            serial_number=validated_serial,
            vendor_id=(
                serial_match.vendor_id
                if serial_match is not None
                else config.vendor_id
            ),
            product_id=(
                serial_match.product_id
                if serial_match is not None
                else config.default_product_id
            ),
        )
    if normalized_port:
        raise RuntimeError(
            f'No attached {config.board_name} board detected on port '
            f'{normalized_port}'
        )

    raise RuntimeError(f'No attached {config.board_name} board detected')


def _run_probe_rs(
    *,
    action: str,
    board: BoardInfo,
    args: Sequence[str],
    config: ProbeRsTargetConfig,
) -> bool:
    try:
        validate_serial_number(
            board.serial_number, probe_name=config.probe_name
        )
    except ValueError as err:
        _LOG.error('%s', err)
        return False

    try:
        probe_rs_bin = resolve_probe_rs()
    except FileNotFoundError as err:
        _LOG.error('%s', err)
        return False
    if probe_rs_bin is None:
        _LOG.error(
            'probe-rs was not found; ensure the Pigweed environment is '
            'activated'
        )
        return False

    cmd = [probe_rs_bin, *args]
    _LOG.debug('Running: %s', ' '.join(cmd))
    try:
        proc = subprocess.run(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            check=False,
            timeout=config.default_probe_timeout_s,
        )
    except subprocess.TimeoutExpired:
        _LOG.error(
            'probe-rs %s timed out after %.1fs',
            action,
            config.default_probe_timeout_s,
        )
        return False
    except OSError as err:
        _LOG.error('Failed to execute probe-rs %s: %s', action, err)
        return False
    if proc.returncode != 0:
        _LOG.error(
            'probe-rs %s failed:\n%s',
            action,
            proc.stdout.decode('utf-8', errors='replace'),
        )
        return False
    return True


def _probe_rs_common_args(
    board: BoardInfo,
    config: ProbeRsTargetConfig,
    chip: str | None = None,
) -> list[str]:
    args = [
        '--probe',
        board.probe_selector(),
        '--chip',
        chip or config.default_chip,
        '--protocol',
        config.protocol,
    ]
    if config.connect_under_reset:
        args.append('--connect-under-reset')
    return args


def download_binary(
    binary: Path,
    board: BoardInfo,
    config: ProbeRsTargetConfig,
    chip: str | None = None,
) -> bool:
    """Downloads `binary` onto `board` and leaves the target halted."""
    resolved = resolve_binary_path(binary)
    if not resolved.is_file():
        _LOG.error('Binary file does not exist: %s', resolved)
        return False

    return _run_probe_rs(
        action='download',
        board=board,
        config=config,
        args=[
            'download',
            *_probe_rs_common_args(board, config, chip=chip),
            str(resolved),
        ],
    )


def reset_board(
    board: BoardInfo,
    config: ProbeRsTargetConfig,
    chip: str | None = None,
) -> bool:
    """Resets `board` so flashed firmware starts running."""
    return _run_probe_rs(
        action='reset',
        board=board,
        config=config,
        args=['reset', *_probe_rs_common_args(board, config, chip=chip)],
    )


def flash(
    binary: Path,
    board: BoardInfo,
    config: ProbeRsTargetConfig,
    chip: str | None = None,
) -> bool:
    """Downloads `binary` to `board` and resets the MCU to start execution."""
    if not download_binary(binary, board, config, chip=chip):
        return False
    if not reset_board(board, config, chip=chip):
        return False
    _LOG.info(
        'Successfully flashed %s to %s (%s)',
        binary.name,
        board.probe_selector(),
        board.dev_name or 'no VCP',
    )
    return True


def create_flash_parser(
    config: ProbeRsTargetConfig,
    description: str | None = None,
) -> argparse.ArgumentParser:
    """Creates argument parser for a probe-rs target flasher."""
    parser = argparse.ArgumentParser(description=description or __doc__)
    parser.add_argument('binary', type=Path, help='Target ELF binary to flash')
    parser.add_argument(
        '--chip',
        default=config.default_chip,
        help='Target chip name for probe-rs',
    )
    parser.add_argument(
        '--probe',
        default=None,
        help='Explicit probe-rs selector (<vid>:<pid>[:<serial>])',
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
        '--verbose',
        '-v',
        action='store_true',
        help='Enable debug logging',
    )
    return parser


def flash_main(
    config: ProbeRsTargetConfig,
    description: str | None = None,
    argv: Sequence[str] | None = None,
) -> int:
    """CLI entry point for flashing a target binary via probe-rs."""
    args = create_flash_parser(config, description=description).parse_args(argv)
    pw_cli.log.install(level=logging.DEBUG if args.verbose else logging.INFO)
    try:
        board = select_board(
            config,
            serial_number=getattr(args, config.serial_dest),
            port=args.port,
            probe=args.probe,
        )
    except (RuntimeError, ValueError) as err:
        _LOG.error('%s', err)
        return 1
    return 0 if flash(args.binary, board, config, chip=args.chip) else 1
