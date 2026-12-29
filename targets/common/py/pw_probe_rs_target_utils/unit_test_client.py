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
"""Forwards on-device unit test requests to pw_target_runner_client."""

from __future__ import annotations

from collections.abc import Sequence
from pathlib import Path

from pw_target_runner import client as target_runner_client

from pw_probe_rs_target_utils.config import ProbeRsTargetConfig


def launch_client(
    binary: Path | str,
    server_port: int,
    config: ProbeRsTargetConfig,
) -> int:
    """Forwards a test binary request to `pw_target_runner_client`."""
    return target_runner_client.launch_client(
        binary=binary,
        server_port=server_port,
        server_suggestion=config.bazel_server_command,
    )


def client_main(
    config: ProbeRsTargetConfig,
    description: str | None = None,
    argv: Sequence[str] | None = None,
) -> int:
    """CLI entry point for a probe-rs target unit test client."""
    return target_runner_client.main(
        default_port=config.default_server_port,
        server_suggestion=config.bazel_server_command,
        description=description,
        argv=argv,
    )
