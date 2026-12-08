# Copyright 2022 The Pigweed Authors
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
"""Embossc wrapper used by the GN, CMake, and Android builds."""

from __future__ import annotations

import builtins
from collections.abc import Iterable, Sequence
import importlib.machinery
import importlib.util
import os
from pathlib import Path
import sys
import types
from typing import Any


def _parse_args(
    argv: Sequence[str],
) -> tuple[Path | None, str | None, list[str]]:
    """Parses optional leading depfile flags before the embossc command."""
    depfile: Path | None = None
    depfile_output: str | None = None
    idx = 0

    while idx < len(argv):
        arg = argv[idx]
        if arg == '--depfile':
            if idx + 1 >= len(argv) or not argv[idx + 1]:
                raise ValueError('--depfile requires a path argument')
            depfile = Path(argv[idx + 1])
            idx += 2
        elif arg == '--depfile-output':
            if idx + 1 >= len(argv) or not argv[idx + 1]:
                raise ValueError('--depfile-output requires a path argument')
            depfile_output = argv[idx + 1]
            idx += 2
        else:
            break

    if (depfile is None) != (depfile_output is None):
        raise ValueError(
            '--depfile and --depfile-output must be specified together'
        )

    embossc_argv = list(argv[idx:])
    if not embossc_argv:
        raise ValueError('Missing embossc script path argument')

    return depfile, depfile_output, embossc_argv


def _extract_emb_path(file: Any, mode: str) -> str | None:
    """Returns the filesystem path if opening a .emb file read-only."""
    if not isinstance(file, (str, os.PathLike)):
        return None
    if 'r' not in mode or any(flag in mode for flag in ('w', 'a', 'x', '+')):
        return None
    path = os.fspath(file)
    if not isinstance(path, str) or not path.endswith('.emb'):
        return None
    return path


def _normalize_dep_path(path: str) -> str:
    """Normalizes a dependency path relative to the current directory."""
    try:
        rel_path = os.path.relpath(path)
    except ValueError:
        # On Windows, os.path.relpath raises ValueError when `path` and cwd are
        # on different drives.
        rel_path = os.path.normpath(path)
    return rel_path.replace('\\', '/')


def _escape_depfile_path(path: str) -> str:
    """Escapes special characters for Ninja/Makefile depfiles."""
    return (
        path.replace('\\', '/')
        .replace('$', '$$')
        .replace('#', r'\#')
        .replace(' ', r'\ ')
    )


def _write_depfile(
    depfile: Path, depfile_output: str, deps: Iterable[str]
) -> None:
    """Writes a single-line Ninja-compatible depfile."""
    normalized_deps = sorted({_normalize_dep_path(dep) for dep in deps})
    if not normalized_deps:
        raise ValueError('Cannot write depfile with no dependencies')
    escaped_output = _escape_depfile_path(depfile_output)
    escaped_deps = [_escape_depfile_path(dep) for dep in normalized_deps]
    line = f'{escaped_output}: {" ".join(escaped_deps)}\n'

    if depfile.parent != Path('.'):
        depfile.parent.mkdir(parents=True, exist_ok=True)
    with depfile.open('w', encoding='utf-8', newline='\n') as out_file:
        out_file.write(line)


def _load_embossc(embossc_path: str) -> types.ModuleType:
    """Loads the embossc script as a Python module."""
    loader = importlib.machinery.SourceFileLoader('embossc', embossc_path)
    spec = importlib.util.spec_from_loader(loader.name, loader)
    assert spec is not None
    main_module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(main_module)
    return main_module


def run(argv: Sequence[str]) -> int:
    """Runs embossc and optionally writes a depfile of opened .emb inputs."""
    try:
        depfile, depfile_output, embossc_argv = _parse_args(argv)
    except ValueError as err:
        print(f'embossc_runner: {err}', file=sys.stderr)
        return 2

    main_module = _load_embossc(embossc_argv[0])

    if depfile is None:
        result = main_module.main(embossc_argv)
        return 0 if result is None else int(result)

    assert depfile_output is not None
    recorded_paths: list[str] = []
    original_open = builtins.open

    def _recording_open(*args: Any, **kwargs: Any) -> Any:
        handle = original_open(*args, **kwargs)
        file = args[0] if args else kwargs.get('file')
        mode = args[1] if len(args) > 1 else kwargs.get('mode', 'r')
        if isinstance(mode, str):
            path = _extract_emb_path(file, mode)
            if path is not None:
                recorded_paths.append(path)
        return handle

    # embossc has no native depfile support
    # (https://github.com/google/emboss/issues/68), so patch builtins.open to
    # record the .emb files opened by emboss_front_end. The empty-recording
    # check below catches upstream changes (such as switching to pathlib or
    # io.open) that would otherwise silently bypass this hook.
    builtins.open = _recording_open  # type: ignore[assignment]
    try:
        result = main_module.main(embossc_argv)
    finally:
        builtins.open = original_open

    exit_code = 0 if result is None else int(result)
    if exit_code == 0:
        if not recorded_paths:
            print(
                'embossc_runner: embossc succeeded without opening any .emb '
                'files via builtins.open; refusing to write an empty depfile',
                file=sys.stderr,
            )
            return 1
        _write_depfile(depfile, depfile_output, recorded_paths)
    return exit_code


if __name__ == '__main__':
    sys.exit(run(sys.argv[1:]))
