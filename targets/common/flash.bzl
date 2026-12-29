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
"""Shared Bazel macro for flashing target ELF binaries via probe-rs."""

load("@bazel_skylib//rules:native_binary.bzl", "native_binary")

def flash_probe_rs_binary(
        *,
        name,
        binary,
        flasher,
        chip = None,
        extra_args = [],
        **kwargs):
    """Creates a runnable target that flashes `binary` using `flasher`.

    Args:
      name: Name of the generated runnable flash target.
      binary: Target producing the ELF binary to flash.
      flasher: Label of the target-specific flasher executable.
      chip: Optional probe-rs target chip identifier passed via `--chip`.
      extra_args: Optional additional arguments passed before the binary path.
      **kwargs: Additional attributes forwarded to native_binary.
    """
    args = []
    if chip:
        args.extend(["--chip", chip])
    args.extend(extra_args)
    args.append("$(rootpath " + str(binary) + ")")
    native_binary(
        name = name,
        src = flasher,
        args = args,
        data = [binary],
        out = name + ".exe",
        **kwargs,
    )
