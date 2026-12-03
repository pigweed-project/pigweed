#!/usr/bin/env python3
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
"""clang-tidy wrapper that selectively enables misc-include-cleaner.

Uses only the Python standard library so it can run directly inside Bazel's
clang-tidy action sandbox without a Pigweed virtualenv.
"""

from __future__ import annotations

from collections.abc import Iterable
import os
from pathlib import Path
import re
import sys

_DEFAULT_EXCEPTIONS_PATH = Path(
    'pw_toolchain/clang_tidy_include_cleaner_exceptions.txt'
)

_BAZEL_OUT_PREFIX_RE = re.compile(r'^bazel-out/[^/]+/(?:bin|genfiles)/')
_WINDOWS_DRIVE_RE = re.compile(r'^[A-Za-z]:')

_FLAGS_WITH_SEPARATE_VALUE = frozenset(
    {
        '-p',
        '--checks',
        '-checks',
        '--config',
        '-config',
        '--config-file',
        '-config-file',
        '--export-fixes',
        '-export-fixes',
        '--extra-arg',
        '-extra-arg',
        '--extra-arg-before',
        '-extra-arg-before',
        '--format-style',
        '-format-style',
        '--header-filter',
        '-header-filter',
        '--exclude-header-filter',
        '-exclude-header-filter',
        '--line-filter',
        '-line-filter',
        '--load',
        '-load',
        '--removed-arg',
        '-removed-arg',
        '--store-check-profile',
        '-store-check-profile',
        '--vfsoverlay',
        '-vfsoverlay',
        '--warnings-as-errors',
        '-warnings-as-errors',
    }
)


def load_exceptions(exceptions_file: Path) -> tuple[str, ...]:
    """Loads repo-relative exception prefixes from a sorted allowlist file."""
    entries: list[str] = []
    for raw_line in exceptions_file.read_text(encoding='utf-8').splitlines():
        line = raw_line.strip()
        if not line or line.startswith('#'):
            continue
        entries.append(line)
    return tuple(entries)


def normalize_repo_path(raw_path: str) -> str | None:
    """Returns a repo-relative POSIX path, or None if external/outside/empty."""
    norm = raw_path.replace('\\', '/')
    while norm.startswith('./'):
        norm = norm[2:]
    norm = _BAZEL_OUT_PREFIX_RE.sub('', norm)
    if (
        not norm
        or norm.startswith(('external/', '../', '/'))
        or _WINDOWS_DRIVE_RE.match(norm)
    ):
        return None
    return norm


def is_exempt(raw_path: str, exceptions: Iterable[str]) -> bool:
    """Returns True if raw_path is exempted from misc-include-cleaner."""
    norm = normalize_repo_path(raw_path)
    if norm is None:
        return True
    for entry in exceptions:
        if entry.endswith('/'):
            if norm.startswith(entry):
                return True
        elif norm == entry or norm.startswith(entry + '/'):
            return True
    return False


def build_clang_tidy_args(
    argv: Iterable[str], exceptions: Iterable[str]
) -> list[str]:
    """Returns clang-tidy CLI args, enabling misc-include-cleaner if clean."""
    argv_list = list(argv)
    try:
        sep_idx = argv_list.index('--')
        tidy_args = argv_list[:sep_idx]
        compiler_args = argv_list[sep_idx:]
    except ValueError:
        tidy_args = argv_list
        compiler_args = []

    sources: list[str] = []
    last_checks_idx: int | None = None
    i = 0
    while i < len(tidy_args):
        arg = tidy_args[i]
        if arg.startswith(('--checks=', '-checks=')):
            last_checks_idx = i
            i += 1
        elif arg in ('--checks', '-checks') and i + 1 < len(tidy_args):
            last_checks_idx = i + 1
            i += 2
        elif arg in _FLAGS_WITH_SEPARATE_VALUE and i + 1 < len(tidy_args):
            i += 2
        elif arg.startswith('-'):
            i += 1
        else:
            sources.append(arg)
            i += 1

    if sources and not any(is_exempt(src, exceptions) for src in sources):
        if last_checks_idx is None:
            tidy_args.append('--checks=misc-include-cleaner')
        else:
            val = tidy_args[last_checks_idx]
            sep = '' if not val or val.endswith('=') else ','
            tidy_args[last_checks_idx] = f'{val}{sep}misc-include-cleaner'

    return [*tidy_args, *compiler_args]


def main() -> int:
    """Executes clang-tidy with misc-include-cleaner enabled if not exempt."""
    clang_tidy_bin = Path(__file__).parent / 'clang-tidy'
    if not _DEFAULT_EXCEPTIONS_PATH.is_file():
        sys.stderr.write(
            'error: missing include-cleaner exceptions file: '
            f'{_DEFAULT_EXCEPTIONS_PATH}\n'
        )
        return 2

    exceptions = load_exceptions(_DEFAULT_EXCEPTIONS_PATH)
    args = build_clang_tidy_args(sys.argv[1:], exceptions)
    os.execv(clang_tidy_bin, [str(clang_tidy_bin), *args])
    return 1  # Unreachable after execv.


if __name__ == '__main__':
    sys.exit(main())
