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
"""Detects attached probe-rs boards and selects their primary UART port."""

from __future__ import annotations

from dataclasses import dataclass
import logging
import re

import serial.tools.list_ports  # type: ignore[import-untyped]

from pw_probe_rs_target_utils.config import ProbeRsTargetConfig

_LOG = logging.getLogger(__name__)

VALID_SERIAL_RE = re.compile(r'^[A-Za-z0-9_-]+$')
_NATURAL_SPLIT_RE = re.compile(r'(\d+)')

_NaturalSortKey = tuple[tuple[int, int | str], ...]


@dataclass(frozen=True)
class BoardInfo:
    """Connection metadata for an attached debug probe and serial port."""

    dev_name: str
    serial_number: str | None
    vendor_id: int
    product_id: int

    def probe_selector(self) -> str:
        """Returns the probe-rs `--probe` selector string."""
        base = f'{self.vendor_id:04x}:{self.product_id:04x}'
        if self.serial_number:
            return f'{base}:{self.serial_number}'
        return base


def normalize_device_name(device: str) -> str:
    """Normalizes serial paths (e.g. macOS `/dev/tty.*` -> `/dev/cu.*`)."""
    if device.startswith('/dev/tty.'):
        return '/dev/cu.' + device[len('/dev/tty.') :]
    return device


def _natural_sort_key(text: str) -> _NaturalSortKey:
    return tuple(
        (0, int(part)) if part.isdigit() else (1, part.lower())
        for part in _NATURAL_SPLIT_RE.split(text)
        if part
    )


def _interface_rank(port: object, config: ProbeRsTargetConfig) -> int:
    parts: list[str] = []
    for attr in ('interface', 'description'):
        val = getattr(port, attr, None)
        if isinstance(val, str) and val:
            parts.append(val.lower())
    label = ' '.join(parts)
    if label:
        for preferred in config.preferred_interface_substrings:
            if preferred.lower() in label:
                return 0
        for deprioritized in config.deprioritized_interface_substrings:
            if deprioritized.lower() in label:
                return 2
    return 1


def _parse_location_interface(
    location: str | None,
) -> tuple[str, _NaturalSortKey]:
    if not location:
        return ('', ())
    base, _, iface = location.partition(':')
    return (base, _natural_sort_key(iface))


def _port_sort_key(
    port: object,
    config: ProbeRsTargetConfig,
) -> tuple[_NaturalSortKey, int, _NaturalSortKey, _NaturalSortKey]:
    location = getattr(port, 'location', None)
    loc_str = location if isinstance(location, str) else ''
    base_loc, iface_key = _parse_location_interface(loc_str)
    device = normalize_device_name(str(getattr(port, 'device', '')))
    return (
        _natural_sort_key(base_loc),
        _interface_rank(port, config),
        iface_key,
        _natural_sort_key(device),
    )


def detect_boards(config: ProbeRsTargetConfig) -> list[BoardInfo]:
    """Discovers connected boards matching `config` via USB VCP enumeration.

    Composite debug probes (such as ST-LINK Dual-VCP or TI XDS110) can expose
    multiple CDC-ACM serial interfaces per physical probe. Ports are sorted by
    USB topology, optional interface preference, parsed USB interface number,
    and natural numeric device order (`COM9 < COM10`), then deduplicated by
    serial number (or base USB location when serial number is absent/empty).
    """
    boards: list[BoardInfo] = []
    seen_keys: set[tuple[str, str]] = set()

    ports = sorted(
        serial.tools.list_ports.comports(),
        key=lambda port: _port_sort_key(port, config),
    )
    for port in ports:
        if port.vid != config.vendor_id or port.pid not in config.product_ids:
            continue

        dev = normalize_device_name(port.device)
        raw_serial = port.serial_number or None
        valid_serial = (
            raw_serial
            if raw_serial is not None and VALID_SERIAL_RE.fullmatch(raw_serial)
            else None
        )
        location = getattr(port, 'location', None)
        base_location = (
            location.partition(':')[0]
            if isinstance(location, str) and location
            else None
        )

        dedup_key: tuple[str, str] | None = None
        if valid_serial is not None:
            dedup_key = ('serial', valid_serial)
        elif base_location is not None:
            dedup_key = ('location', base_location)
        elif raw_serial is not None:
            dedup_key = ('raw_serial', raw_serial)

        if dedup_key is not None:
            if dedup_key in seen_keys:
                continue
            seen_keys.add(dedup_key)

        if raw_serial is not None and valid_serial is None:
            _LOG.warning('Ignoring invalid USB serial descriptor on %s', dev)

        boards.append(
            BoardInfo(
                dev_name=dev,
                serial_number=valid_serial,
                vendor_id=port.vid,
                product_id=port.pid,
            )
        )
        _LOG.debug(
            'Detected %s: port=%s serial=%s',
            config.board_name,
            dev,
            valid_serial,
        )

    return boards


def detect_main(config: ProbeRsTargetConfig) -> None:
    """CLI entry point that detects and logs attached boards."""
    import pw_cli.log  # pylint: disable=import-outside-toplevel

    pw_cli.log.install()
    boards = detect_boards(config)
    if not boards:
        _LOG.info('No attached %s boards detected', config.board_name)
        return
    for idx, board in enumerate(boards):
        _LOG.info(
            'Board %d: port=%s probe=%s',
            idx,
            board.dev_name,
            board.probe_selector(),
        )
