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
"""Configuration dataclass for probe-rs target utilities."""

from __future__ import annotations

from dataclasses import dataclass


@dataclass(frozen=True)
class ProbeRsTargetConfig:  # pylint: disable=too-many-instance-attributes
    """Board-specific USB, probe-rs, and unit-test runner parameters."""

    #: Human-readable board name used in logs and error messages.
    board_name: str
    #: Human-readable debug probe name (e.g. ``'ST-LINK'`` or ``'XDS110'``).
    probe_name: str
    #: 16-bit USB Vendor ID (VID) used to filter attached debug probes.
    vendor_id: int
    #: Allowed 16-bit USB Product IDs (PIDs) for this board's debug probe.
    product_ids: frozenset[int]
    #: Fallback 16-bit USB PID used by :func:`flasher.select_board` when a
    #: serial number is supplied explicitly without a matching USB VCP device.
    default_product_id: int
    #: Default ``--chip`` target identifier passed to ``probe-rs``.
    default_chip: str
    #: Long CLI flag (must start with ``--``, e.g. ``'--stlink-serial'``) used
    #: to pass a probe USB serial number.
    serial_flag: str
    #: Default TCP port for ``pw_target_runner_server`` and its client.
    default_server_port: int
    #: Suggested Bazel command displayed by ``pw_target_runner_client`` when no
    #: unit-test server is running.
    bazel_server_command: str
    #: Fallback console script name on ``PATH`` for the per-board test runner.
    runner_console_script: str
    #: Optional import path of a Bazel ``pw_py_importable_runfile`` module
    #: pointing to the per-board unit-test runner executable.
    runner_runfile_module: str | None = None
    #: Case-insensitive substrings matched against pyserial ``interface`` and
    #: ``description`` fields to prioritize the primary UART on composite
    #: probes. Takes precedence over ``deprioritized_interface_substrings``.
    preferred_interface_substrings: tuple[str, ...] = ()
    #: Case-insensitive substrings matched against pyserial ``interface`` and
    #: ``description`` fields to deprioritize auxiliary serial ports.
    deprioritized_interface_substrings: tuple[str, ...] = ()
    #: Help text for the ``--port`` CLI option.
    uart_port_help: str = 'Virtual COM Port serial path'
    #: Default serial console baud rate for capturing on-device test output.
    default_baud: int = 115200
    #: Default maximum duration in seconds to wait for on-device test output.
    default_test_timeout_s: float = 15.0
    #: Default subprocess timeout in seconds for ``probe-rs`` invocations.
    default_probe_timeout_s: float = 30.0
    #: Debug probe wire protocol passed to ``probe-rs --protocol``.
    protocol: str = 'swd'
    #: Whether to pass ``--connect-under-reset`` to ``probe-rs``.
    connect_under_reset: bool = True

    @property
    def serial_dest(self) -> str:
        """Argparse attribute name derived from `serial_flag`."""
        return self.serial_flag.lstrip('-').replace('-', '_')
