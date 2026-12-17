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
"""Internal helpers for resolving pw_target_runner Bazel runfiles."""

from __future__ import annotations

import importlib
from pathlib import Path

try:
    from python.runfiles import runfiles  # type: ignore[import-not-found]
except ImportError:
    runfiles = None  # type: ignore[assignment]


def resolve_runfile_command(
    runfile_module: str,
    fallback_command: str,
) -> str:
    """Returns a Bazel runfile binary path, or `fallback_command` outside Bazel.

    Falls back to `fallback_command` when `python.runfiles` is unavailable,
    `runfile_module` is not present, or no Bazel runfiles environment is active
    (`runfiles.Create()` returns `None`).

    Args:
        runfile_module: Import path of the `pw_py_importable_runfile` module.
        fallback_command: Executable name to use via `PATH` outside Bazel.

    Returns:
        Resolved path to the Bazel runfile executable, or `fallback_command`.

    Raises:
        FileNotFoundError: If `runfile_module` is imported in an active Bazel
            runfiles environment but the target binary cannot be located on
            disk.
    """
    if runfiles is None:
        return fallback_command
    try:
        mod = importlib.import_module(runfile_module)
    except ImportError:
        return fallback_command
    rlocation = getattr(mod, 'RLOCATION', None)
    if rlocation is None:
        return fallback_command
    rf = runfiles.Create()
    if rf is None:
        return fallback_command
    resolved = rf.Rlocation(*rlocation)
    if not resolved or not Path(resolved).is_file():
        raise FileNotFoundError(
            f'Bazel runfile {runfile_module!r} resolved to missing binary: '
            f'{resolved!r}'
        )
    return resolved
