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
"""Upstream Pigweed pw_env_setup action to fetch Python wheels via Bazel."""

from __future__ import annotations

from pathlib import Path
from typing import Any

from pw_env_setup import bazel_pip_cache_action

# LINT.IfChange(upstream_python_wheels)
_SUPPORTED_PYTHON_VERSIONS = ('3.11', '3.12', '3.13', '3.14')
_LOCKFILE_REL_DIR = Path(
    'pw_env_setup', 'py', 'pw_env_setup', 'virtualenv_setup'
)

# Matches the platforms configured in MODULE.bazel pip.parse
# `requirements_by_platform`.
_LOCKFILES_BY_PLATFORM: dict[tuple[str, str], Path] = {
    ('linux', 'x86_64'): _LOCKFILE_REL_DIR
    / 'upstream_requirements_linux_lock.txt',
    ('linux', 'aarch64'): _LOCKFILE_REL_DIR
    / 'upstream_requirements_linux_lock.txt',
    ('darwin', 'arm64'): _LOCKFILE_REL_DIR
    / 'upstream_requirements_darwin_lock.txt',
    ('windows', 'x86_64'): _LOCKFILE_REL_DIR
    / 'upstream_requirements_windows_lock.txt',
    ('windows', 'aarch64'): _LOCKFILE_REL_DIR
    / 'upstream_requirements_windows_lock.txt',
}
# pylint: disable-next=line-too-long
# LINT.ThenChange(//MODULE.bazel:upstream_python_wheels, //pw_env_setup/bazel/upstream_wheels/BUILD.bazel:upstream_python_wheels)

_BAZEL_TARGET = (
    '//pw_env_setup/bazel/upstream_wheels:python_wheels_{version_nodot}'
)


def run_action(env: Any = None) -> None:
    """Project action to populate pip_cache with upstream Pigweed wheels."""
    bazel_pip_cache_action.run_action_impl(
        env=env,
        lockfiles_by_platform=_LOCKFILES_BY_PLATFORM,
        supported_python_versions=_SUPPORTED_PYTHON_VERSIONS,
        bazel_target=_BAZEL_TARGET,
    )
