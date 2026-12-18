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
"""Unified diff parser for `pw_review`."""

from __future__ import annotations

from collections.abc import Mapping, Sequence
from dataclasses import dataclass, fields
from enum import Enum
import functools
from pathlib import PurePosixPath
import re
from typing import Any

# Matches unified diff hunk headers such as "@@ -10,4 +12,6 @@" or
# "@@ -1 +1 @@" (omitted counts default to 1).
_HUNK_HEADER_RE = re.compile(r"^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@")
# Splits a multi-file Git patch at each "diff --git " header line.
_FILE_DIFF_SPLIT_RE = re.compile(r"(?m)^(?=diff --git )")
_COMBINED_DIFF_RE = re.compile(r"(?m)^diff --(?:cc|combined) ")
# Standard ("a"/"b") and mnemonic ("c"/"i"/"o"/"w") Git diff prefixes.
_GIT_PREFIX_CHARS = frozenset({"a", "b", "c", "i", "o", "w"})
_GIT_ESCAPES: Mapping[str, str] = {
    '"': '"',
    "\\": "\\",
    "a": "\a",
    "b": "\b",
    "f": "\f",
    "n": "\n",
    "r": "\r",
    "t": "\t",
    "v": "\v",
}


class FileStatus(str, Enum):
    """Change type for a file represented in a unified diff."""

    MODIFIED = "modified"
    ADDED = "added"
    DELETED = "deleted"
    RENAMED = "renamed"
    COPIED = "copied"


def _split_lf_lines(text: str) -> list[str]:
    """Splits `text` only on LF/CRLF, preserving bare CR and form feeds."""
    if not text:
        return []
    lines = text.split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    return [line[:-1] if line.endswith("\r") else line for line in lines]


def _parse_hunk_header(line: str) -> tuple[int, int, int, int] | None:
    """Parses `@@ -old[,old_cnt] +new[,new_cnt] @@`, defaulting count to 1."""
    m = _HUNK_HEADER_RE.match(line)
    if m is None:
        return None
    old_start = int(m.group(1))
    old_count = int(m.group(2)) if m.group(2) is not None else 1
    new_start = int(m.group(3))
    new_count = int(m.group(4)) if m.group(4) is not None else 1
    return old_start, old_count, new_start, new_count


def _require_str_tuple(value: Any, field_name: str) -> tuple[str, ...]:
    if isinstance(value, (str, bytes)) or not isinstance(value, Sequence):
        raise ValueError(
            f"FileDiff field '{field_name}' must be a sequence of strings"
        )
    out: list[str] = []
    for item in value:
        if not isinstance(item, str):
            raise ValueError(
                f"FileDiff field '{field_name}' entries must be strings"
            )
        out.append(item)
    return tuple(out)


def _has_windows_drive_prefix(path: str) -> bool:
    return (
        len(path) >= 2
        and path[1] == ":"
        and path[0].isascii()
        and path[0].isalpha()
    )


def _has_unsafe_chars(path: str) -> bool:
    return (
        "\\" in path
        or "\0" in path
        or any(
            ord(ch) < 0x20 or ord(ch) == 0x7F or not ch.isprintable()
            for ch in path
        )
    )


def is_safe_repo_path(path: str) -> bool:
    """Returns True if `path` is a canonical repo-relative POSIX path."""
    if (
        not path
        or path == "/dev/null"
        or _has_windows_drive_prefix(path)
        or _has_unsafe_chars(path)
    ):
        return False
    p = PurePosixPath(path)
    return (
        bool(p.parts)
        and not p.is_absolute()
        and ".." not in p.parts
        and "." not in p.parts
        and p.as_posix() == path
    )


@dataclass(frozen=True)
class FileDiff:
    """Parsed unified diff for a single changed file."""

    path: str
    added_lines: tuple[str, ...]
    removed_lines: tuple[str, ...]
    raw_diff: str
    status: FileStatus = FileStatus.MODIFIED
    old_path: str | None = None

    @property
    def touched_paths(self) -> tuple[str, ...]:
        """Returns all repo-relative paths touched by this file change."""
        if (
            self.status == FileStatus.RENAMED
            and self.old_path is not None
            and self.old_path != self.path
        ):
            return (self.old_path, self.path)
        return (self.path,)

    @property
    def changed_line_count(self) -> int:
        """Returns the total number of added and removed lines."""
        return len(self.added_lines) + len(self.removed_lines)

    @functools.cached_property
    def changed_text(self) -> str:
        """Text searched when evaluating rule `triggers` regexes."""
        return "\n".join((*self.added_lines, *self.removed_lines))

    @functools.cached_property
    def numbered_diff(self) -> str:
        """Formats the diff with new-file line numbers on each hunk line."""
        out: list[str] = []
        lineno: int | None = None
        old_rem = 0
        new_rem = 0
        for line in _split_lf_lines(self.raw_diff):
            if parsed := _parse_hunk_header(line):
                _, old_rem, lineno, new_rem = parsed
                out.append(line)
            elif lineno is None or (old_rem == 0 and new_rem == 0):
                out.append(line)
            elif line.startswith("\\"):
                out.append(line)
            elif line.startswith("-") and old_rem > 0:
                out.append(f"     -{line[1:]}")
                old_rem -= 1
            elif line.startswith("+") and new_rem > 0:
                out.append(f"{lineno:4d} +{line[1:]}")
                lineno += 1
                new_rem -= 1
            elif (
                (line.startswith(" ") or line == "")
                and old_rem > 0
                and new_rem > 0
            ):
                body = line[1:] if line.startswith(" ") else ""
                out.append(f"{lineno:4d}  {body}")
                lineno += 1
                old_rem -= 1
                new_rem -= 1
            else:
                out.append(line)
        return "\n".join(out)

    @functools.cached_property
    def hunk_line_ranges(self) -> tuple[tuple[int, int], ...]:
        """Returns 1-based new-file `(start, end)` line ranges per hunk."""
        ranges: list[tuple[int, int]] = []
        hunk_start: int | None = None
        lineno: int | None = None
        old_rem = 0
        new_rem = 0
        for line in _split_lf_lines(self.raw_diff):
            if parsed := _parse_hunk_header(line):
                if (
                    hunk_start is not None
                    and lineno is not None
                    and lineno > hunk_start
                ):
                    ranges.append((hunk_start, lineno - 1))
                _, old_rem, hunk_start, new_rem = parsed
                lineno = hunk_start
            elif lineno is None or (old_rem == 0 and new_rem == 0):
                continue
            elif line.startswith("\\"):
                continue
            elif line.startswith("-") and old_rem > 0:
                old_rem -= 1
            elif line.startswith("+") and new_rem > 0:
                lineno += 1
                new_rem -= 1
            elif (
                (line.startswith(" ") or line == "")
                and old_rem > 0
                and new_rem > 0
            ):
                lineno += 1
                old_rem -= 1
                new_rem -= 1
        if (
            hunk_start is not None
            and lineno is not None
            and lineno > hunk_start
        ):
            ranges.append((hunk_start, lineno - 1))
        return tuple(ranges)

    def contains_line(self, line: int) -> bool:
        """Returns True if 1-based new-file `line` falls inside a diff hunk."""
        return any(start <= line <= end for start, end in self.hunk_line_ranges)

    @classmethod
    def from_dict(cls, data: Mapping[str, Any]) -> FileDiff:
        """Constructs a `FileDiff` from serialized plan data."""
        if not isinstance(data, Mapping):
            raise TypeError("file diff must be a mapping")
        allowed = frozenset(f.name for f in fields(cls))
        if extra := sorted(str(k) for k in set(data) - allowed):
            raise ValueError(f"Unknown key(s) in file diff: {', '.join(extra)}")
        path = data["path"]
        if not isinstance(path, str) or not is_safe_repo_path(path):
            raise ValueError(f"Unsafe file diff path: {path!r}")
        old_path = data.get("old_path")
        if old_path is not None and (
            not isinstance(old_path, str) or not is_safe_repo_path(old_path)
        ):
            raise ValueError(f"Unsafe file diff old_path: {old_path!r}")
        raw_diff = data.get("raw_diff", "")
        if not isinstance(raw_diff, str):
            raise ValueError("FileDiff field 'raw_diff' must be a string")
        return cls(
            path=path,
            added_lines=_require_str_tuple(
                data.get("added_lines", ()), "added_lines"
            ),
            removed_lines=_require_str_tuple(
                data.get("removed_lines", ()), "removed_lines"
            ),
            raw_diff=raw_diff,
            status=FileStatus(data.get("status", FileStatus.MODIFIED.value)),
            old_path=old_path,
        )


def _consume_quoted_git_token(text: str) -> tuple[str, str] | None:
    """Consumes a C-quoted Git path token, decoding octal UTF-8 escapes."""
    if not text.startswith('"'):
        return None
    raw_bytes = bytearray()
    idx = 1
    length = len(text)
    while idx < length:
        ch = text[idx]
        if ch == '"':
            try:
                return raw_bytes.decode("utf-8"), text[idx + 1 :]
            except UnicodeDecodeError:
                return None
        if ch == "\\":
            if idx + 1 >= length:
                return None
            if idx + 3 < length and all(
                "0" <= c <= "7" for c in text[idx + 1 : idx + 4]
            ):
                byte_val = int(text[idx + 1 : idx + 4], 8)
                if byte_val > 0xFF:
                    return None
                raw_bytes.append(byte_val)
                idx += 4
                continue
            nxt = text[idx + 1]
            # Keep unrecognized escapes with their backslash so
            # is_safe_repo_path() rejects them fail-closed.
            escaped = _GIT_ESCAPES.get(nxt, f"\\{nxt}")
            raw_bytes.extend(escaped.encode("utf-8"))
            idx += 2
            continue
        raw_bytes.extend(ch.encode("utf-8"))
        idx += 1
    return None


def _unquote_git_path(raw: str, *, strip_tab_suffix: bool = False) -> str:
    if raw.startswith('"'):
        parsed = _consume_quoted_git_token(raw)
        if parsed is not None:
            value, rest = parsed
            if not rest or (strip_tab_suffix and rest.startswith("\t")):
                return value
    if strip_tab_suffix:
        return raw.split("\t", 1)[0]
    return raw


def _has_git_prefix(token: str) -> bool:
    return len(token) > 2 and token[1] == "/" and token[0] in _GIT_PREFIX_CHARS


def _has_distinct_git_prefixes(lhs: str, rhs: str) -> bool:
    return _has_git_prefix(lhs) and _has_git_prefix(rhs) and lhs[0] != rhs[0]


def _split_git_prefix_pair(lhs: str, rhs: str) -> tuple[str, str, str, str]:
    """Extracts `(src_pfx, dst_pfx, a_path, b_path)` from header tokens."""
    if _has_distinct_git_prefixes(lhs, rhs):
        return lhs[:2], rhs[:2], lhs[2:], rhs[2:]
    return "", "", lhs, rhs


def _parse_diff_git_header(line: str) -> tuple[str, str, str, str] | None:
    """Parses `diff --git <lhs> <rhs>` into `(src_pfx, dst_pfx, a, b)`."""
    rest = line.removeprefix("diff --git ")
    lhs: str | None = None
    rhs: str | None = None
    if rest.startswith('"'):
        first = _consume_quoted_git_token(rest)
        if first is None or not first[1].startswith(" "):
            return None
        lhs, rhs_raw = first[0], first[1][1:]
        if rhs_raw.startswith('"'):
            second = _consume_quoted_git_token(rhs_raw)
            if second is None or second[1]:
                return None
            rhs = second[0]
        else:
            rhs = rhs_raw
    elif rest.endswith('"'):
        search_from = 0
        while (idx := rest.find(' "', search_from)) != -1:
            second = _consume_quoted_git_token(rest[idx + 1 :])
            if second is not None and not second[1]:
                lhs, rhs = rest[:idx], second[0]
                break
            search_from = idx + 1
    else:
        half = (len(rest) - 1) // 2
        if len(rest) % 2 == 1 and rest[half] == " ":
            cand_l, cand_r = rest[:half], rest[half + 1 :]
            if cand_l == cand_r or (
                _has_distinct_git_prefixes(cand_l, cand_r)
                and cand_l[2:] == cand_r[2:]
            ):
                lhs, rhs = cand_l, cand_r
        if lhs is None and _has_git_prefix(rest):
            for pfx in ("b/", "w/", "i/", "o/", "c/", "a/"):
                if pfx[0] == rest[0]:
                    continue
                marker = f" {pfx}"
                if marker in rest:
                    lhs, rhs_tail = rest.split(marker, 1)
                    rhs = f"{pfx}{rhs_tail}"
                    break
        if lhs is None and rest.count(" ") == 1:
            lhs, rhs = rest.split(" ", 1)

    if lhs is None or rhs is None:
        return None
    src_pfx, dst_pfx, a_path, b_path = _split_git_prefix_pair(lhs, rhs)
    if not a_path or not b_path:
        return None
    return src_pfx, dst_pfx, a_path, b_path


def _strip_diff_path(raw: str, prefix: str) -> str:
    cleaned = _unquote_git_path(raw, strip_tab_suffix=True)
    if cleaned == "/dev/null":
        return cleaned
    if prefix:
        return cleaned.removeprefix(prefix)
    return cleaned


def _resolve_chunk_identity(
    *,
    git_a: str | None,
    git_b: str | None,
    from_path: str | None,
    to_path: str | None,
    rename_from: str | None,
    rename_to: str | None,
    copy_from: str | None,
    copy_to: str | None,
    is_new: bool,
    is_deleted: bool,
) -> tuple[str, FileStatus, str | None]:
    if rename_from is not None and rename_to is not None:
        if not is_safe_repo_path(rename_from):
            raise ValueError(
                f"Unsafe rename source path in diff: {rename_from!r}"
            )
        if not is_safe_repo_path(rename_to):
            raise ValueError(
                f"Unsafe rename target path in diff: {rename_to!r}"
            )
        return rename_to, FileStatus.RENAMED, rename_from

    if copy_from is not None and copy_to is not None:
        if not is_safe_repo_path(copy_from):
            raise ValueError(f"Unsafe copy source path in diff: {copy_from!r}")
        if not is_safe_repo_path(copy_to):
            raise ValueError(f"Unsafe copy target path in diff: {copy_to!r}")
        return copy_to, FileStatus.COPIED, copy_from

    if to_path == "/dev/null" or is_deleted:
        deleted_path = (
            from_path
            if from_path is not None and from_path != "/dev/null"
            else git_a
        )
        if deleted_path is None:
            raise ValueError("Missing path for deleted file diff chunk")
        if not is_safe_repo_path(deleted_path):
            raise ValueError(f"Unsafe deleted path in diff: {deleted_path!r}")
        return deleted_path, FileStatus.DELETED, None

    if from_path == "/dev/null" or is_new:
        added_path = (
            to_path if to_path is not None and to_path != "/dev/null" else git_b
        )
        if added_path is None:
            raise ValueError("Missing path for added file diff chunk")
        if not is_safe_repo_path(added_path):
            raise ValueError(f"Unsafe added path in diff: {added_path!r}")
        return added_path, FileStatus.ADDED, None

    modified_path = to_path if to_path is not None else git_b
    if modified_path is None:
        raise ValueError("Unable to determine file path for diff chunk")
    if not is_safe_repo_path(modified_path):
        raise ValueError(f"Unsafe file path in diff: {modified_path!r}")
    return modified_path, FileStatus.MODIFIED, None


def _infer_plain_diff_prefixes(
    from_raw: str | None, to_raw: str | None
) -> tuple[str, str]:
    """Infers `a/`/`b/` prefixes for plain diffs without `diff --git`."""
    from_val = (
        _unquote_git_path(from_raw, strip_tab_suffix=True)
        if from_raw is not None
        else None
    )
    to_val = (
        _unquote_git_path(to_raw, strip_tab_suffix=True)
        if to_raw is not None
        else None
    )
    from_is_a = from_val is not None and from_val.startswith("a/")
    to_is_b = to_val is not None and to_val.startswith("b/")
    if from_is_a and (to_is_b or to_val == "/dev/null"):
        return "a/", "b/"
    if to_is_b and from_val == "/dev/null":
        return "a/", "b/"
    return "", ""


@dataclass
class _ChunkHeaders:
    has_git_header: bool = False
    git_header: tuple[str, str, str, str] | None = None
    from_raw: str | None = None
    to_raw: str | None = None
    rename_from: str | None = None
    rename_to: str | None = None
    copy_from: str | None = None
    copy_to: str | None = None
    is_new: bool = False
    is_deleted: bool = False


def _record_header_line(hdr: _ChunkHeaders, line: str) -> None:
    if line.startswith("diff --git "):
        hdr.has_git_header = True
        hdr.git_header = _parse_diff_git_header(line)
    elif line.startswith("--- "):
        hdr.from_raw = line.removeprefix("--- ")
    elif line.startswith("+++ "):
        hdr.to_raw = line.removeprefix("+++ ")
    elif line.startswith("rename from "):
        hdr.rename_from = _unquote_git_path(line.removeprefix("rename from "))
    elif line.startswith("rename to "):
        hdr.rename_to = _unquote_git_path(line.removeprefix("rename to "))
    elif line.startswith("copy from "):
        hdr.copy_from = _unquote_git_path(line.removeprefix("copy from "))
    elif line.startswith("copy to "):
        hdr.copy_to = _unquote_git_path(line.removeprefix("copy to "))
    elif line.startswith("new file mode "):
        hdr.is_new = True
    elif line.startswith("deleted file mode "):
        hdr.is_deleted = True


def _parse_file_chunk(lines: Sequence[str]) -> FileDiff:
    hdr = _ChunkHeaders()
    added_lines: list[str] = []
    removed_lines: list[str] = []
    raw_lines: list[str] = []
    seen_hunk = False
    old_rem = 0
    new_rem = 0

    for line in lines:
        in_hunk = old_rem > 0 or new_rem > 0
        if not in_hunk and (parsed_hunk := _parse_hunk_header(line)):
            _, old_rem, _, new_rem = parsed_hunk
            seen_hunk = True
            raw_lines.append(line)
            continue

        if in_hunk:
            raw_lines.append(line)
            if line.startswith("\\"):
                continue
            if line.startswith("+") and new_rem > 0:
                added_lines.append(line[1:])
                new_rem -= 1
            elif line.startswith("-") and old_rem > 0:
                removed_lines.append(line[1:])
                old_rem -= 1
            elif (
                (line.startswith(" ") or line == "")
                and old_rem > 0
                and new_rem > 0
            ):
                old_rem -= 1
                new_rem -= 1
            continue

        if seen_hunk:
            # Allow trailing "\ No newline at end of file" right after a hunk,
            # but stop before format-patch email signatures ("-- \n2.45.0").
            if line.startswith("\\"):
                raw_lines.append(line)
            elif line == "-- ":
                break
            continue

        if line == "-- ":
            break
        _record_header_line(hdr, line)
        if raw_lines or line:
            raw_lines.append(line)

    if hdr.git_header is not None:
        src_pfx, dst_pfx, git_a, git_b = hdr.git_header
    else:
        git_a = None
        git_b = None
        src_pfx, dst_pfx = (
            ("", "")
            if hdr.has_git_header
            else _infer_plain_diff_prefixes(hdr.from_raw, hdr.to_raw)
        )
    from_path = (
        _strip_diff_path(hdr.from_raw, src_pfx)
        if hdr.from_raw is not None
        else None
    )
    to_path = (
        _strip_diff_path(hdr.to_raw, dst_pfx)
        if hdr.to_raw is not None
        else None
    )

    path, status, old_path = _resolve_chunk_identity(
        git_a=git_a,
        git_b=git_b,
        from_path=from_path,
        to_path=to_path,
        rename_from=hdr.rename_from,
        rename_to=hdr.rename_to,
        copy_from=hdr.copy_from,
        copy_to=hdr.copy_to,
        is_new=hdr.is_new,
        is_deleted=hdr.is_deleted,
    )

    if not seen_hunk:
        while raw_lines and raw_lines[-1] == "":
            raw_lines.pop()

    return FileDiff(
        path=path,
        added_lines=tuple(added_lines),
        removed_lines=tuple(removed_lines),
        raw_diff="\n".join(raw_lines),
        status=status,
        old_path=old_path,
    )


def _split_plain_unified_diff(lines: Sequence[str]) -> list[list[str]]:
    """Splits non-Git unified diff (`diff -u`) lines into per-file chunks."""
    chunks: list[list[str]] = []
    current: list[str] = []
    old_rem = 0
    new_rem = 0
    idx = 0
    total = len(lines)
    while idx < total:
        line = lines[idx]
        in_hunk = old_rem > 0 or new_rem > 0
        if not in_hunk and (parsed_hunk := _parse_hunk_header(line)):
            _, old_rem, _, new_rem = parsed_hunk
            if current:
                current.append(line)
            idx += 1
            continue
        if in_hunk:
            current.append(line)
            if line.startswith("+") and new_rem > 0:
                new_rem -= 1
            elif line.startswith("-") and old_rem > 0:
                old_rem -= 1
            elif (
                (line.startswith(" ") or line == "")
                and old_rem > 0
                and new_rem > 0
            ):
                old_rem -= 1
                new_rem -= 1
            idx += 1
            continue
        if (
            line.startswith("--- ")
            and idx + 1 < total
            and lines[idx + 1].startswith("+++ ")
        ):
            if current:
                chunks.append(current)
            current = [line, lines[idx + 1]]
            idx += 2
            continue
        if current:
            current.append(line)
        idx += 1
    if current:
        chunks.append(current)
    return chunks


def _merge_typechange_pairs(files: list[FileDiff]) -> list[FileDiff]:
    """Merges consecutive DELETED+ADDED chunks for a Git typechange."""
    merged: list[FileDiff] = []
    idx = 0
    while idx < len(files):
        curr = files[idx]
        if idx + 1 < len(files):
            nxt = files[idx + 1]
            if curr.path == nxt.path and {curr.status, nxt.status} == {
                FileStatus.DELETED,
                FileStatus.ADDED,
            }:
                merged.append(
                    FileDiff(
                        path=curr.path,
                        added_lines=(*curr.added_lines, *nxt.added_lines),
                        removed_lines=(*curr.removed_lines, *nxt.removed_lines),
                        raw_diff=f"{curr.raw_diff}\n{nxt.raw_diff}",
                        status=FileStatus.MODIFIED,
                    )
                )
                idx += 2
                continue
        merged.append(curr)
        idx += 1
    return merged


def parse_unified_diff(diff_text: str) -> list[FileDiff]:
    """Parses unified diff text into per-file `FileDiff` records.

    Preserves modified, added, deleted (`+++ /dev/null`), renamed
    (`rename from`/`rename to`), and copied (`copy from`/`copy to`) files.
    Raises `ValueError` on unsafe paths, combined/merge diffs, unparseable
    chunks, or non-empty input containing no unified diff headers.
    """
    if not diff_text.strip():
        return []
    if _COMBINED_DIFF_RE.search(diff_text):
        raise ValueError(
            "Combined/merge diffs (diff --cc / diff --combined) are not "
            "supported."
        )

    git_chunks = _FILE_DIFF_SPLIT_RE.split(diff_text)
    if any(chunk.startswith("diff --git ") for chunk in git_chunks):
        # Skip chunk 0 preamble (e.g. `git format-patch` / `git show` headers)
        # when explicit `diff --git` sections are present.
        file_chunks = [
            _split_lf_lines(chunk)
            for chunk in git_chunks
            if chunk.startswith("diff --git ")
        ]
    else:
        file_chunks = _split_plain_unified_diff(_split_lf_lines(diff_text))
        if not file_chunks:
            raise ValueError(
                "Patch input is non-empty but contains no unified diff headers."
            )

    parsed = [_parse_file_chunk(lines) for lines in file_chunks]
    return _merge_typechange_pairs(parsed)
