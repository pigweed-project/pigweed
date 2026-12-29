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
"""Internal helpers for resolving Bazel pw_py_importable_runfile binaries."""

from __future__ import annotations

import importlib
from pathlib import Path

try:
    from python.runfiles import runfiles  # type: ignore[import-not-found]
except ImportError:
    runfiles = None  # type: ignore[assignment]


def resolve_optional_runfile(runfile_module: str) -> str | None:
    """Resolves a Bazel `pw_py_importable_runfile` executable if active.

    Returns ``None`` when ``python.runfiles`` is unavailable,
    ``runfile_module`` cannot be imported, it lacks ``RLOCATION``, or no Bazel
    runfiles environment is active (``runfiles.Create()`` returns ``None``).

    Args:
        runfile_module: Import path of the generated
            ``pw_py_importable_runfile`` module.

    Returns:
        Resolved path to the Bazel runfile executable, or ``None`` outside
        Bazel.

    Raises:
        FileNotFoundError: If ``runfile_module`` is imported in an active Bazel
            runfiles environment but the target binary cannot be located on
            disk.
    """
    if runfiles is None:
        return None
    try:
        mod = importlib.import_module(runfile_module)
    except ImportError:
        return None
    rlocation = getattr(mod, 'RLOCATION', None)
    if rlocation is None:
        return None
    rf = runfiles.Create()
    if rf is None:
        return None
    resolved = rf.Rlocation(*rlocation)
    if not resolved or not Path(resolved).is_file():
        raise FileNotFoundError(
            f'Bazel runfile {runfile_module!r} resolved to missing binary: '
            f'{resolved!r}'
        )
    return resolved
