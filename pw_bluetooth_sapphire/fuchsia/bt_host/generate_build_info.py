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
"""Generates a key=value build_info.txt file from Bazel workspace status.

The generated file is packaged into bt-host at data/build_info.txt (mounted
at /pkg/data/build_info.txt), where bthost::BuildInfo reads it at startup
for syslog output and publishes it on bt-host's root/build_info Inspect node.

Each line is a single UTF-8 key=value entry (embedded CR/LF characters in
values are replaced with spaces and surrounding whitespace is stripped).
Keys are emitted in the following order:

  commit: STABLE_GIT_COMMIT (40-char HEAD SHA-1), or "unknown".
  dirty: "true" if STABLE_GIT_TREE_DIRTY is 1/true/yes, else "false".
  branch: STABLE_GIT_BRANCH (branch name, "HEAD" if detached, or "unknown").
  upstream: STABLE_GIT_UPSTREAM (e.g. "origin/main"), or "unknown".
  merge_base: STABLE_GIT_MERGE_BASE (SHA-1), or "unknown".
  fuchsia_sdk_version: Top-level "id" from --sdk-manifest, or "unknown".
  fuchsia_api_level: --fuchsia-api-level value, or "unknown".
  build_timestamp: BUILD_TIMESTAMP Unix epoch formatted as UTC ISO-8601
    (YYYY-MM-DDTHH:MM:SSZ), sanitized raw string if non-integer, or
    "unknown" when unstamped or absent.
  local_commit_count: Total commits in upstream..HEAD before truncation
    (max of STABLE_GIT_LOCAL_COMMIT_COUNT and parsed local_commit entries).
  local_commit: Zero to MAX_LOCAL_COMMITS lines (newest first) from
    tab-delimited STABLE_GIT_LOCAL_COMMITS; older commits are omitted.

BUILD_USER, BUILD_HOST, and other workspace status keys are ignored. See
//pw_build_info/git_workspace_status_command.sh and //pw_build_info/docs.rst
for how the STABLE_GIT_* inputs are computed.

Example (clean unstamped CI build):

  commit=bc5b7f3b81eb3f0a7430102280ce2622bc4f3214
  dirty=false
  branch=HEAD
  upstream=origin/main
  merge_base=bc5b7f3b81eb3f0a7430102280ce2622bc4f3214
  fuchsia_sdk_version=33.20260911.5.1
  fuchsia_api_level=31
  build_timestamp=unknown
  local_commit_count=0

Example (stamped local developer build with 2 unsubmitted commits):

  commit=8299ec8bbc04abcdef0123456789abcdef012345
  dirty=true
  branch=fix-pairing
  upstream=origin/main
  merge_base=bc5b7f3b81eb3f0a7430102280ce2622bc4f3214
  fuchsia_sdk_version=33.20260911.5.1
  fuchsia_api_level=31
  build_timestamp=2026-09-15T04:30:00Z
  local_commit_count=2
  local_commit=8299ec8bbc04 Fix pairing (Change-Id: I111)
  local_commit=0b31f36b0c32 Roll SDK (Reviewed-on: https://pwrev.dev/466865)
"""

import argparse
from collections.abc import Iterable
from datetime import datetime, timezone
import json
from pathlib import Path

# Matches bthost::BuildInfo::kMaxInspectLocalCommits. Older commits beyond
# this are dropped from the list; local_commit_count still reports the total.
MAX_LOCAL_COMMITS = 64


def _sanitize_single_line(value: str) -> str:
    return value.replace("\r", " ").replace("\n", " ").strip()


def load_status_files(paths: Iterable[Path]) -> dict[str, str]:
    """Loads space-delimited KEY VALUE lines from Bazel status files.

    Files are read in order (later files override duplicate keys), with
    invalid UTF-8 bytes replaced by U+FFFD.
    """
    status: dict[str, str] = {}
    for path in paths:
        with path.open("r", encoding="utf-8", errors="replace") as handle:
            for raw_line in handle:
                line = raw_line.rstrip("\r\n")
                if not line:
                    continue
                key, sep, value = line.partition(" ")
                if key:
                    status[key] = value if sep else ""
    return status


def read_sdk_version(manifest_path: Path | None) -> str:
    """Extracts the Fuchsia SDK "id" from @fuchsia_sdk//:meta/manifest.json.

    Returns "unknown" when manifest_path is None, and raises OSError or
    ValueError when the manifest cannot be read or lacks a non-empty string
    "id".
    """
    if manifest_path is None:
        return "unknown"
    with manifest_path.open("r", encoding="utf-8") as handle:
        data = json.load(handle)
    if not isinstance(data, dict):
        raise ValueError(f"Expected JSON object in {manifest_path}")
    sdk_id = data.get("id")
    if not isinstance(sdk_id, str) or not sdk_id.strip():
        raise ValueError(f"Missing non-empty 'id' in {manifest_path}")
    return _sanitize_single_line(sdk_id)


def format_timestamp(raw_timestamp: str) -> str:
    """Formats a Bazel BUILD_TIMESTAMP Unix epoch as UTC ISO-8601.

    Returns "unknown" if empty, or the sanitized input string if non-integer.
    """
    cleaned = raw_timestamp.strip()
    if not cleaned:
        return "unknown"
    try:
        epoch_seconds = int(cleaned)
        return datetime.fromtimestamp(epoch_seconds, tz=timezone.utc).strftime(
            "%Y-%m-%dT%H:%M:%SZ"
        )
    except (ValueError, OverflowError, OSError):
        return _sanitize_single_line(cleaned)


def format_build_info(
    status: dict[str, str],
    *,
    fuchsia_sdk_version: str = "unknown",
    fuchsia_api_level: str = "unknown",
) -> str:
    """Renders build provenance in the module's key=value build_info format."""
    commit = (
        _sanitize_single_line(status.get("STABLE_GIT_COMMIT", "")) or "unknown"
    )
    raw_dirty = status.get("STABLE_GIT_TREE_DIRTY", "").strip().lower()
    dirty = "true" if raw_dirty in ("1", "true", "yes") else "false"
    branch = (
        _sanitize_single_line(status.get("STABLE_GIT_BRANCH", "")) or "unknown"
    )
    upstream = (
        _sanitize_single_line(status.get("STABLE_GIT_UPSTREAM", ""))
        or "unknown"
    )
    merge_base = (
        _sanitize_single_line(status.get("STABLE_GIT_MERGE_BASE", ""))
        or "unknown"
    )

    raw_commits = status.get("STABLE_GIT_LOCAL_COMMITS", "")
    local_commits = [
        cleaned
        for entry in raw_commits.split("\t")
        if (cleaned := _sanitize_single_line(entry))
    ]

    raw_count = status.get("STABLE_GIT_LOCAL_COMMIT_COUNT", "").strip()
    try:
        local_commit_count = max(int(raw_count), len(local_commits))
    except ValueError:
        local_commit_count = len(local_commits)
    del local_commits[MAX_LOCAL_COMMITS:]

    build_timestamp = format_timestamp(status.get("BUILD_TIMESTAMP", ""))
    sdk_ver = _sanitize_single_line(fuchsia_sdk_version) or "unknown"
    api_lvl = _sanitize_single_line(fuchsia_api_level) or "unknown"

    lines = [
        f"commit={commit}",
        f"dirty={dirty}",
        f"branch={branch}",
        f"upstream={upstream}",
        f"merge_base={merge_base}",
        f"fuchsia_sdk_version={sdk_ver}",
        f"fuchsia_api_level={api_lvl}",
        f"build_timestamp={build_timestamp}",
        f"local_commit_count={local_commit_count}",
    ]
    for entry in local_commits:
        lines.append(f"local_commit={entry}")

    return "\n".join(lines) + "\n"


def _parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument(
        "--status-file",
        action="append",
        dest="status_files",
        type=Path,
        default=[],
        help="Path to a Bazel workspace status file.",
    )
    parser.add_argument(
        "--sdk-manifest",
        type=Path,
        default=None,
        help="Optional path to @fuchsia_sdk//:meta/manifest.json.",
    )
    parser.add_argument(
        "--fuchsia-api-level",
        default="unknown",
        help="Fuchsia API level used when building the package.",
    )
    parser.add_argument(
        "--output",
        type=Path,
        required=True,
        help="Destination build_info.txt path.",
    )
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = _parse_args(argv)
    status = load_status_files(args.status_files)
    sdk_version = read_sdk_version(args.sdk_manifest)
    rendered = format_build_info(
        status,
        fuchsia_sdk_version=sdk_version,
        fuchsia_api_level=args.fuchsia_api_level,
    )
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(rendered, encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
