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
"""Reusable pw_env_setup action helper to fetch Python wheels via Bazel.

Downstream projects can define a thin ``project_actions`` module that delegates
to :func:`run_action_impl` with their own Bazel wheel target, supported Python
versions, and platform lockfiles.
"""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import stat
import subprocess
import sys
import tempfile
from typing import Any, Callable, Collection, Mapping, Sequence, Union
import urllib.parse

DEFAULT_SKIP_ENV_VAR = 'PW_SKIP_BAZEL_PIP_CACHE'
DEFAULT_ENV_VAR_NAME = 'PW_PIP_CACHE_DIR'
DEFAULT_PIP_CACHE_DIR_NAME = 'pip_cache'

_STAMP_FILENAME = '.wheels.json'

_ARCH_ALIASES: dict[str, str] = {
    'amd64': 'x86_64',
    'arm64': 'aarch64',
}

# Avoid PEP 604 `|` at runtime: pw_env_setup project actions run under system
# Python (e.g. Python 3.9 on stock macOS) before bootstrapping the virtualenv.
LockfileSpec = Union[Path, str, Sequence[Union[Path, str]]]
TargetSpec = Union[str, Callable[[str], str]]


def _normalize_platform(system: str, machine: str) -> tuple[str, str]:
    sys_name = system.lower()
    mach_name = machine.lower()
    mach_name = _ARCH_ALIASES.get(mach_name, mach_name)
    return sys_name, mach_name


def _host_platform(
    system: str | None = None,
    machine: str | None = None,
) -> tuple[str, str]:
    return _normalize_platform(
        system if system is not None else platform.system(),
        machine if machine is not None else platform.machine(),
    )


def _lockfiles_for_host(
    lockfiles_by_platform: Mapping[tuple[str, str], LockfileSpec],
    workspace_root: Path,
    system: str | None = None,
    machine: str | None = None,
) -> list[Path] | None:
    """Returns resolved lockfile paths for the host, or None if unsupported."""
    normalized_map = {
        _normalize_platform(sys_key, mach_key): spec
        for (sys_key, mach_key), spec in lockfiles_by_platform.items()
    }
    spec = normalized_map.get(_host_platform(system, machine))
    if spec is None:
        return None

    raw_paths: Sequence[Path | str] = (
        (spec,) if isinstance(spec, (str, Path)) else spec
    )
    resolved: list[Path] = []
    for raw_path in raw_paths:
        path = Path(raw_path)
        if not path.is_absolute():
            path = workspace_root / path
        resolved.append(path)
    return resolved


def _detect_python_version(python_exe: str) -> str:
    """Returns the '<major>.<minor>' version string for python_exe."""
    output = subprocess.check_output(
        [
            python_exe,
            '-c',
            (
                'import sys; '
                'print(f"{sys.version_info.major}.{sys.version_info.minor}")'
            ),
        ],
        stderr=subprocess.STDOUT,
        text=True,
    )
    return output.strip()


def _resolve_target(bazel_target: TargetSpec, python_version: str) -> str:
    """Resolves a target label from a template string or callable."""
    if callable(bazel_target):
        return bazel_target(python_version)
    return bazel_target.format(
        version=python_version,
        version_nodot=python_version.replace('.', ''),
    )


def _compute_cache_digest(
    python_version: str,
    target_label: str,
    lockfiles: Sequence[Path],
    system: str,
    machine: str,
) -> str:
    """Computes a SHA-256 digest of inputs that determine the wheel set."""
    hasher = hashlib.sha256()
    for part in (python_version, target_label, system, machine):
        hasher.update(part.encode('utf-8'))
        hasher.update(b'\0')
    for lockfile in lockfiles:
        hasher.update(str(lockfile).encode('utf-8'))
        hasher.update(b'\0')
        hasher.update(lockfile.read_bytes())
        hasher.update(b'\0')
    return hasher.hexdigest()


def _is_cache_up_to_date(pip_cache_dir: Path, expected_digest: str) -> bool:
    """Returns True if the cache stamp matches and all expected wheels exist."""
    stamp_path = pip_cache_dir / _STAMP_FILENAME
    try:
        data = json.loads(stamp_path.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return False

    if not isinstance(data, dict) or data.get('digest') != expected_digest:
        return False

    wheels = data.get('wheels')
    if not isinstance(wheels, list) or not wheels:
        return False

    for name in wheels:
        if not isinstance(name, str) or not name.endswith('.whl'):
            return False
        wheel_path = pip_cache_dir / name
        try:
            if not wheel_path.is_file() or wheel_path.stat().st_size == 0:
                return False
        except OSError:
            return False

    return True


def _file_uri_to_path(
    uri: str,
    is_windows: bool | None = None,
) -> Path | None:
    """Converts a Bazel BEP file:// URI to a local filesystem Path."""
    parsed = urllib.parse.urlparse(uri)
    if parsed.scheme != 'file':
        return None

    windows = (os.name == 'nt') if is_windows is None else is_windows
    path_str = urllib.parse.unquote(parsed.path)

    if windows:
        if parsed.netloc and parsed.netloc.lower() != 'localhost':
            unc_path = path_str.replace('/', '\\')
            return Path(f'\\\\{parsed.netloc}{unc_path}')
        if len(path_str) >= 3 and path_str[0] == '/' and path_str[2] == ':':
            path_str = path_str[1:]

    return Path(path_str)


def _default_output_group_ids(completed: dict[str, Any]) -> list[str]:
    """Returns namedSetOfFiles IDs from the 'default' output group."""
    ids: list[str] = []
    for group in completed.get('outputGroup', ()):
        if group.get('name') != 'default':
            continue
        for file_set in group.get('fileSets', ()):
            fs_id = file_set.get('id')
            if isinstance(fs_id, str):
                ids.append(fs_id)
    return ids


def _strip_canonical_repo_prefix(label: str) -> str:
    """Strips a leading Bazel canonical repo '@@' prefix if present."""
    if label.startswith('@@'):
        return label[2:]
    return label


def _parse_bep_file(
    bep_path: Path,
    target_label: str,
) -> tuple[dict[str, dict[str, Any]], list[str]]:
    """Reads BEP JSON lines and returns (named_sets, root_set_ids)."""
    named_sets: dict[str, dict[str, Any]] = {}
    root_set_ids: list[str] = []
    target_succeeded: bool | None = None
    expected_label = _strip_canonical_repo_prefix(target_label)

    with open(bep_path, 'r', encoding='utf-8') as ins:
        for raw_line in ins:
            line = raw_line.strip()
            if not line:
                continue
            event = json.loads(line)
            event_id = event.get('id', {})

            if 'namedSetOfFiles' in event:
                set_id = event_id.get('namedSet', {}).get('id')
                if isinstance(set_id, str):
                    named_sets[set_id] = event['namedSetOfFiles']

            completed_label = event_id.get('targetCompleted', {}).get('label')
            if (
                'completed' in event
                and isinstance(completed_label, str)
                and _strip_canonical_repo_prefix(completed_label)
                == expected_label
            ):
                completed = event['completed']
                target_succeeded = bool(completed.get('success', False))
                root_set_ids.extend(_default_output_group_ids(completed))

    if target_succeeded is not True:
        raise RuntimeError(
            f'Bazel BEP did not report successful completion for {target_label}'
        )

    return named_sets, root_set_ids


def _extract_wheel_paths_from_bep(
    bep_path: Path,
    target_label: str,
    is_windows: bool | None = None,
) -> list[Path]:
    """Parses Bazel BEP JSON and returns the .whl files produced by target."""
    named_sets, root_set_ids = _parse_bep_file(bep_path, target_label)

    wheels_by_name: dict[str, Path] = {}
    visited: set[str] = set()
    queue = list(root_set_ids)

    while queue:
        set_id = queue.pop()
        if set_id in visited:
            continue
        visited.add(set_id)

        file_set_data = named_sets.get(set_id, {})
        for file_entry in file_set_data.get('files', ()):
            uri = file_entry.get('uri', '')
            if not uri.endswith('.whl'):
                continue
            path = _file_uri_to_path(uri, is_windows=is_windows)
            if path is not None:
                wheels_by_name[path.name] = path

        for child in file_set_data.get('fileSets', ()):
            child_id = child.get('id')
            if isinstance(child_id, str) and child_id not in visited:
                queue.append(child_id)

    return [wheels_by_name[name] for name in sorted(wheels_by_name)]


def _unlink_writable(path: Path) -> None:
    """Removes a file, clearing read-only bits first if needed (Windows)."""
    try:
        path.unlink()
    except PermissionError:
        path.chmod(path.stat().st_mode | stat.S_IWRITE)
        path.unlink()


def _link_or_copy(src: Path, dst: Path) -> None:
    """Hardlinks src to dst, falling back to an atomic copy across devices."""
    try:
        os.link(src, dst)
        return
    except OSError:
        pass

    fd, tmp_name = tempfile.mkstemp(
        dir=dst.parent, prefix=f'.{dst.name}.', suffix='.tmp'
    )
    os.close(fd)
    tmp_path = Path(tmp_name)
    try:
        shutil.copy2(src, tmp_path)
        os.replace(tmp_path, dst)
    except BaseException:
        if tmp_path.exists():
            _unlink_writable(tmp_path)
        raise


def _sync_wheels(wheel_paths: list[Path], pip_cache_dir: Path) -> list[str]:
    """Materializes wheel_paths into pip_cache_dir and prunes stale wheels."""
    pip_cache_dir.mkdir(parents=True, exist_ok=True)
    expected_names = {path.name for path in wheel_paths}

    for existing in pip_cache_dir.glob('*.whl'):
        if existing.name not in expected_names:
            _unlink_writable(existing)

    for src in wheel_paths:
        dst = pip_cache_dir / src.name
        if dst.exists() or dst.is_symlink():
            if dst.exists():
                try:
                    if os.path.samefile(src, dst):
                        continue
                except OSError:
                    pass
                src_stat = src.stat()
                dst_stat = dst.stat()
                if (
                    not dst.is_symlink()
                    and dst_stat.st_size == src_stat.st_size
                    and int(dst_stat.st_mtime) == int(src_stat.st_mtime)
                ):
                    continue
            _unlink_writable(dst)
        _link_or_copy(src, dst)

    return sorted(expected_names)


def _write_stamp(
    pip_cache_dir: Path,
    digest: str,
    wheels: list[str],
) -> None:
    """Atomically writes the cache digest stamp file."""
    stamp_path = pip_cache_dir / _STAMP_FILENAME
    payload = json.dumps(
        {'digest': digest, 'wheels': sorted(wheels)},
        indent=2,
        sort_keys=True,
    )
    fd, tmp_name = tempfile.mkstemp(
        dir=pip_cache_dir, prefix='.wheels.', suffix='.tmp'
    )
    os.close(fd)
    tmp_path = Path(tmp_name)
    try:
        tmp_path.write_text(payload + '\n', encoding='utf-8')
        os.replace(tmp_path, stamp_path)
    except BaseException:
        if tmp_path.exists():
            _unlink_writable(tmp_path)
        raise


def _is_windows_luci() -> bool:
    """Returns True when running on a Windows LUCI / Swarming bot."""
    return platform.system().lower() == 'windows' and bool(
        os.environ.get('LUCI_CONTEXT') or os.environ.get('SWARMING_BOT_ID')
    )


def _shutdown_bazel_on_windows_luci(
    bazel: str,
    workspace_root: Path,
    log_file: Any,
) -> None:
    """Shuts down the Bazel server on Windows LUCI bots.

    On Windows LUCI bots, a background Bazel server (``java.exe``) holds open
    ``windows_jni.dll`` in the task temp directory and locks files under the
    checkout, causing Swarming's post-task cleanup to hard-fail the task after
    the recipe exits.
    """
    if not _is_windows_luci():
        return
    shutdown_cmd = [bazel, 'shutdown']
    print(shutdown_cmd, file=log_file, flush=True)
    subprocess.call(
        shutdown_cmd,
        cwd=workspace_root,
        stdout=log_file,
        stderr=subprocess.STDOUT,
        stdin=subprocess.DEVNULL,
    )


def _run_bazel_build(
    bazel: str,
    workspace_root: Path,
    target_label: str,
    bep_path: Path,
    log_path: Path,
    extra_bazel_args: Sequence[str] = (),
) -> None:
    """Runs bazel build for target_label, logging output to log_path."""
    log_path.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        bazel,
        'build',
        '--noshow_progress',
        '--noshow_loading_progress',
        '--experimental_convenience_symlinks=ignore',
        f'--build_event_json_file={bep_path}',
        *extra_bazel_args,
        target_label,
    ]
    with open(log_path, 'w', encoding='utf-8') as log_file:
        print(cmd, file=log_file, flush=True)
        try:
            returncode = subprocess.call(
                cmd,
                cwd=workspace_root,
                stdout=log_file,
                stderr=subprocess.STDOUT,
                stdin=subprocess.DEVNULL,
            )
        finally:
            _shutdown_bazel_on_windows_luci(bazel, workspace_root, log_file)

    if returncode != 0:
        output = log_path.read_text(encoding='utf-8', errors='replace')
        raise subprocess.CalledProcessError(returncode, cmd, output=output)


def run_action_impl(  # pylint: disable=too-many-arguments,too-many-locals
    env: Any,
    *,
    lockfiles_by_platform: Mapping[tuple[str, str], LockfileSpec],
    supported_python_versions: Collection[str],
    bazel_target: TargetSpec,
    workspace_root: Path | str | None = None,
    pip_cache_dir_name: str = DEFAULT_PIP_CACHE_DIR_NAME,
    env_var_name: str = DEFAULT_ENV_VAR_NAME,
    skip_env_var: str = DEFAULT_SKIP_ENV_VAR,
    extra_bazel_args: Sequence[str] = (),
) -> None:
    """Populates a local pip_cache directory with wheels fetched via Bazel.

    Args:
        env: ``pw_env_setup.environment.Environment`` instance passed to a
            ``project_actions`` plugin's ``run_action(env=...)``.
        lockfiles_by_platform: Mapping of ``(os_name, arch)`` pairs (such as
            ``('linux', 'x86_64')``, ``('darwin', 'arm64')``,
            ``('windows', 'amd64')``) to one or more lockfile paths. Relative
            paths are resolved against ``workspace_root``. Architecture aliases
            (``amd64``/``x86_64``, ``arm64``/``aarch64``) are normalized.
        supported_python_versions: Collection of ``'<major>.<minor>'`` Python
            version strings (e.g. ``('3.11', '3.13')``) supported by
            ``bazel_target``.
        bazel_target: Bazel target label to build. May be a static label, a
            format string accepting ``{version}`` (e.g. ``'3.11'``) and
            ``{version_nodot}`` (e.g. ``'311'``), or a callable taking the
            ``'<major>.<minor>'`` Python version string and returning a label.
        workspace_root: Bazel workspace directory to invoke Bazel from.
            Defaults to ``PW_PROJECT_ROOT`` (falling back to ``PW_ROOT``).
        pip_cache_dir_name: Subdirectory created under
            ``_PW_ACTUAL_ENVIRONMENT_ROOT`` to hold fetched wheels.
        env_var_name: Environment variable set on ``env`` to the cache dir.
        skip_env_var: Environment variable name that skips Bazel when truthy.
        extra_bazel_args: Additional arguments passed to ``bazel build``.
    """
    if env is None:
        raise ValueError(f"Missing 'env', got {env!r}")

    with env():
        env_root = Path(os.environ['_PW_ACTUAL_ENVIRONMENT_ROOT'])
        pip_cache_dir = env_root / pip_cache_dir_name
        pip_cache_dir.mkdir(parents=True, exist_ok=True)
        env.set(env_var_name, str(pip_cache_dir))

        if skip_env_var and os.environ.get(skip_env_var):
            return

        if workspace_root is not None:
            resolved_root = Path(workspace_root)
        else:
            root_str = os.environ.get('PW_PROJECT_ROOT') or os.environ.get(
                'PW_ROOT'
            )
            if not root_str:
                return
            resolved_root = Path(root_str)

        system, machine = _host_platform()
        lockfiles = _lockfiles_for_host(
            lockfiles_by_platform,
            resolved_root,
            system=system,
            machine=machine,
        )
        if not lockfiles or not all(path.is_file() for path in lockfiles):
            return

        bazel = shutil.which('bazel') or shutil.which('bazelisk')
        if not bazel:
            return

        python_exe = shutil.which('python3') or sys.executable
        python_version = _detect_python_version(python_exe)
        if python_version not in supported_python_versions:
            return

        target_label = _resolve_target(bazel_target, python_version)
        digest = _compute_cache_digest(
            python_version=python_version,
            target_label=target_label,
            lockfiles=lockfiles,
            system=system,
            machine=machine,
        )
        if 'PW_ENVSETUP_FULL' not in os.environ and _is_cache_up_to_date(
            pip_cache_dir, digest
        ):
            return

        log_path = env_root / 'logs' / 'bazel-pip-cache.log'

        with tempfile.TemporaryDirectory() as tmp_dir:
            bep_path = Path(tmp_dir) / 'bep.json'
            _run_bazel_build(
                bazel=bazel,
                workspace_root=resolved_root,
                target_label=target_label,
                bep_path=bep_path,
                log_path=log_path,
                extra_bazel_args=extra_bazel_args,
            )
            wheel_paths = _extract_wheel_paths_from_bep(bep_path, target_label)

        wheels = _sync_wheels(wheel_paths, pip_cache_dir)
        _write_stamp(pip_cache_dir, digest, wheels)
