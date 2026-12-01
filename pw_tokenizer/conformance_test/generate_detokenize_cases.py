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
"""Generates Rust detokenizer conformance tests from a YAML definition."""

from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path
import re
import sys
from typing import Any

import yaml

from pw_build import generated_tests
from pw_codegen import cpp, rust

DEFAULT_TOKEN_PREFIX = "$"
_UINT32_MAX = 2**32 - 1
_MAX_BYTE_VAL = 0xFF
_IDENT_RE = re.compile(r"^[a-z][a-z0-9_]*$")

_ALLOWED_TOP_LEVEL_KEYS = frozenset({"suites"})
_ALLOWED_SUITE_KEYS = frozenset(
    {"name", "database", "text_cases", "binary_cases"}
)
_ALLOWED_DB_ENTRY_KEYS = frozenset(
    {"token", "format_string", "domain", "date_removed"}
)
_ALLOWED_TEXT_CASE_KEYS = frozenset(
    {"test_id", "input_text", "expected_output", "domain", "prefix"}
)
_ALLOWED_BINARY_CASE_KEYS = frozenset(
    {
        "test_id",
        "input_data",
        "expected_output",
        "expected_output_with_errors",
        "is_ok",
        "domain",
        "expected_remaining_bytes",
        "expected_decoding_errors",
    }
)


@dataclass(frozen=True)
class NormalizedDatabaseEntry:
    """Represents a token database entry in a conformance test suite."""

    token: int
    format_string: str
    domain: str
    date_removed: str


@dataclass(frozen=True)
class NormalizedTextCase:
    """Represents a text detokenization conformance test case."""

    test_id: str
    input_text: str
    expected_output: str
    domain: str
    prefix: str


@dataclass(frozen=True)
class NormalizedBinaryCase:
    """Represents a binary detokenization conformance test case."""

    test_id: str
    input_data: bytes
    expected_output: str
    expected_output_with_errors: str | None
    is_ok: bool
    domain: str
    expected_remaining_bytes: int | None
    expected_decoding_errors: int | None


@dataclass(frozen=True)
class NormalizedSuite:
    """Represents a named detokenizer conformance test suite."""

    name: str
    database: tuple[NormalizedDatabaseEntry, ...]
    text_cases: tuple[NormalizedTextCase, ...]
    binary_cases: tuple[NormalizedBinaryCase, ...]


def rust_opt_string(value: str | None) -> str:
    """Formats an optional string as a Rust `Option<&'static str>`."""
    if value is None:
        return "None"
    return f"Some({rust.string_literal(value)})"


def _require_dict(value: Any, label: str) -> dict[str, Any]:
    if not isinstance(value, dict):
        raise ValueError(f"Expected mapping for {label}, got {value!r}")
    return value


def _require_allowed_keys(
    mapping: dict[str, Any], allowed: frozenset[str], context: str
) -> None:
    unknown = set(mapping) - allowed
    if unknown:
        raise ValueError(f"{context} has unknown keys: {sorted(unknown)}")


def _require_str(value: Any, label: str) -> str:
    if not isinstance(value, str):
        raise ValueError(f"Expected string for {label}, got {value!r}")
    return value


def _require_key(mapping: dict[str, Any], key: str, context: str) -> Any:
    if key not in mapping:
        raise ValueError(f"{context} is missing required key {key!r}")
    return mapping[key]


def _require_key_str(mapping: dict[str, Any], key: str, context: str) -> str:
    return _require_str(_require_key(mapping, key, context), f"{context}.{key}")


def _str_or_default(
    mapping: dict[str, Any], key: str, default: str, context: str
) -> str:
    if key not in mapping:
        return default
    return _require_str(mapping[key], f"{context}.{key}")


def _optional_str(
    mapping: dict[str, Any], key: str, context: str
) -> str | None:
    if key not in mapping:
        return None
    return _require_str(mapping[key], f"{context}.{key}")


def _require_bool(mapping: dict[str, Any], key: str, context: str) -> bool:
    val = _require_key(mapping, key, context)
    if not isinstance(val, bool):
        raise ValueError(f"Expected bool for {context}.{key}, got {val!r}")
    return val


def _require_u32(value: Any, label: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise ValueError(f"Expected integer for {label}, got {value!r}")
    if not 0 <= value <= _UINT32_MAX:
        raise ValueError(
            f"{label} value {value} is out of range [0, {_UINT32_MAX}]"
        )
    return value


def _optional_u32(
    mapping: dict[str, Any], key: str, context: str
) -> int | None:
    if key not in mapping:
        return None
    return _require_u32(mapping[key], f"{context}.{key}")


def _validate_identifier(value: Any, kind: str, context: str) -> str:
    name = _require_str(value, context)
    if not name:
        raise ValueError(f"{context} has empty {kind}")
    # Preserve C++ identifier compatibility alongside Rust so the shared YAML
    # suite can drive a future C++ conformance runner (`TEST(suite, test_id)`).
    if (
        not _IDENT_RE.match(name)
        or "__" in name
        or not cpp.is_identifier(name)
        or not rust.is_identifier(name)
    ):
        raise ValueError(
            f"{context} has invalid {kind} {name!r}; expected non-reserved "
            "snake_case identifier"
        )
    return name


def _parse_input_bytes(raw_val: Any, context: str) -> bytes:
    """Parses binary input_data from a YAML string, bytes, or int list."""
    if isinstance(raw_val, bytes):
        return raw_val
    if isinstance(raw_val, str):
        try:
            return raw_val.encode("latin-1")
        except UnicodeEncodeError as exc:
            raise ValueError(
                f"{context}.input_data contains non-latin-1 characters"
            ) from exc
    if isinstance(raw_val, list):
        out = bytearray()
        for item_idx, item in enumerate(raw_val):
            if isinstance(item, bool) or not isinstance(item, int):
                raise ValueError(
                    f"{context}.input_data[{item_idx}] expected byte int, "
                    f"got {item!r}"
                )
            if not 0 <= item <= _MAX_BYTE_VAL:
                raise ValueError(
                    f"{context}.input_data[{item_idx}] byte {item} out of "
                    "range [0, 255]"
                )
            out.append(item)
        return bytes(out)
    raise ValueError(f"Unsupported {context}.input_data value: {raw_val!r}")


def _list_or_empty(
    mapping: dict[str, Any], key: str, context: str
) -> list[Any]:
    if key not in mapping:
        return []
    val = mapping[key]
    if not isinstance(val, list):
        raise ValueError(f"Expected list for {context}.{key}, got {val!r}")
    return val


def _require_unique_test_id(
    case: dict[str, Any],
    suite_name: str,
    seen_test_ids: set[str],
    context: str,
) -> str:
    test_id = _validate_identifier(
        _require_key(case, "test_id", context), "test_id", f"{context}.test_id"
    )
    if test_id in seen_test_ids:
        raise ValueError(
            f"Duplicate test_id in suite {suite_name!r}: {test_id!r}"
        )
    seen_test_ids.add(test_id)
    return test_id


def _load_database_entries(
    raw_suite: dict[str, Any], suite_name: str
) -> tuple[NormalizedDatabaseEntry, ...]:
    entries: list[NormalizedDatabaseEntry] = []
    for entry_idx, raw_entry_val in enumerate(
        _list_or_empty(raw_suite, "database", f"suite[{suite_name}]")
    ):
        entry_ctx = f"suite[{suite_name}].database[{entry_idx}]"
        entry = _require_dict(raw_entry_val, entry_ctx)
        _require_allowed_keys(entry, _ALLOWED_DB_ENTRY_KEYS, entry_ctx)
        entries.append(
            NormalizedDatabaseEntry(
                token=_require_u32(
                    _require_key(entry, "token", entry_ctx),
                    f"{entry_ctx}.token",
                ),
                format_string=_require_key_str(
                    entry, "format_string", entry_ctx
                ),
                domain=_str_or_default(entry, "domain", "", entry_ctx),
                date_removed=_str_or_default(
                    entry, "date_removed", "", entry_ctx
                ),
            )
        )
    return tuple(entries)


def _load_text_cases(
    raw_suite: dict[str, Any], suite_name: str, seen_test_ids: set[str]
) -> tuple[NormalizedTextCase, ...]:
    text_cases: list[NormalizedTextCase] = []
    for tc_idx, raw_tc_val in enumerate(
        _list_or_empty(raw_suite, "text_cases", f"suite[{suite_name}]")
    ):
        tc_ctx = f"suite[{suite_name}].text_cases[{tc_idx}]"
        tc = _require_dict(raw_tc_val, tc_ctx)
        _require_allowed_keys(tc, _ALLOWED_TEXT_CASE_KEYS, tc_ctx)
        test_id = _require_unique_test_id(tc, suite_name, seen_test_ids, tc_ctx)

        case_ctx = f"suite[{suite_name}].text_case[{test_id}]"
        prefix = _str_or_default(tc, "prefix", DEFAULT_TOKEN_PREFIX, case_ctx)
        if len(prefix) != 1:
            raise ValueError(
                f"{case_ctx}.prefix must be a single character, got {prefix!r}"
            )
        text_cases.append(
            NormalizedTextCase(
                test_id=test_id,
                input_text=_require_key_str(tc, "input_text", case_ctx),
                expected_output=_require_key_str(
                    tc, "expected_output", case_ctx
                ),
                domain=_str_or_default(tc, "domain", "", case_ctx),
                prefix=prefix,
            )
        )
    return tuple(text_cases)


def _load_binary_cases(
    raw_suite: dict[str, Any], suite_name: str, seen_test_ids: set[str]
) -> tuple[NormalizedBinaryCase, ...]:
    binary_cases: list[NormalizedBinaryCase] = []
    for bc_idx, raw_bc_val in enumerate(
        _list_or_empty(raw_suite, "binary_cases", f"suite[{suite_name}]")
    ):
        bc_ctx = f"suite[{suite_name}].binary_cases[{bc_idx}]"
        bc = _require_dict(raw_bc_val, bc_ctx)
        _require_allowed_keys(bc, _ALLOWED_BINARY_CASE_KEYS, bc_ctx)
        test_id = _require_unique_test_id(bc, suite_name, seen_test_ids, bc_ctx)

        case_ctx = f"suite[{suite_name}].binary_case[{test_id}]"
        input_data = _parse_input_bytes(
            _require_key(bc, "input_data", case_ctx), case_ctx
        )
        expected_output = _require_key_str(bc, "expected_output", case_ctx)
        expected_output_with_errors = _optional_str(
            bc, "expected_output_with_errors", case_ctx
        )
        is_ok = _require_bool(bc, "is_ok", case_ctx)
        expected_remaining_bytes = _optional_u32(
            bc, "expected_remaining_bytes", case_ctx
        )
        expected_decoding_errors = _optional_u32(
            bc, "expected_decoding_errors", case_ctx
        )
        if is_ok:
            if (
                expected_output_with_errors is not None
                and expected_output_with_errors != expected_output
            ):
                raise ValueError(
                    f"{case_ctx}.expected_output_with_errors must match "
                    "expected_output when is_ok is true"
                )
            if (
                expected_remaining_bytes is not None
                and expected_remaining_bytes != 0
            ):
                raise ValueError(
                    f"{case_ctx}.expected_remaining_bytes must be 0 when "
                    f"is_ok is true, got {expected_remaining_bytes}"
                )
            if (
                expected_decoding_errors is not None
                and expected_decoding_errors != 0
            ):
                raise ValueError(
                    f"{case_ctx}.expected_decoding_errors must be 0 when "
                    f"is_ok is true, got {expected_decoding_errors}"
                )

        binary_cases.append(
            NormalizedBinaryCase(
                test_id=test_id,
                input_data=input_data,
                expected_output=expected_output,
                expected_output_with_errors=expected_output_with_errors,
                is_ok=is_ok,
                domain=_str_or_default(bc, "domain", "", case_ctx),
                expected_remaining_bytes=expected_remaining_bytes,
                expected_decoding_errors=expected_decoding_errors,
            )
        )
    return tuple(binary_cases)


def load_suites(yaml_path: Path) -> list[NormalizedSuite]:
    """Loads and normalizes detokenizer conformance test suites from YAML."""
    raw = yaml.safe_load(yaml_path.read_text(encoding="utf-8"))
    if not isinstance(raw, dict):
        raise ValueError(f"Top-level YAML in {yaml_path} must be a mapping")
    _require_allowed_keys(raw, _ALLOWED_TOP_LEVEL_KEYS, f"YAML {yaml_path}")

    raw_suites = raw.get("suites")
    if not isinstance(raw_suites, list):
        raise ValueError(f"'suites' in {yaml_path} must be a list")

    suites: list[NormalizedSuite] = []
    seen_suite_names: set[str] = set()
    for suite_idx, raw_suite_val in enumerate(raw_suites):
        suite_ctx = f"suite[{suite_idx}]"
        raw_suite = _require_dict(raw_suite_val, suite_ctx)
        _require_allowed_keys(raw_suite, _ALLOWED_SUITE_KEYS, suite_ctx)
        suite_name = _validate_identifier(
            _require_key(raw_suite, "name", suite_ctx),
            "name",
            f"{suite_ctx}.name",
        )
        if suite_name in seen_suite_names:
            raise ValueError(
                f"Duplicate suite name in {yaml_path}: {suite_name!r}"
            )
        seen_suite_names.add(suite_name)

        seen_test_ids: set[str] = set()
        suites.append(
            NormalizedSuite(
                name=suite_name,
                database=_load_database_entries(raw_suite, suite_name),
                text_cases=_load_text_cases(
                    raw_suite, suite_name, seen_test_ids
                ),
                binary_cases=_load_binary_cases(
                    raw_suite, suite_name, seen_test_ids
                ),
            )
        )

    return suites


def main(argv: Sequence[str] | None = None) -> int:
    """CLI entry point for generating detokenizer conformance test files."""
    return generated_tests.jinja_main(
        lambda yaml_path: {"suites": load_suites(yaml_path)},
        description=__doc__,
        extra_filters={
            "rust_opt_string": rust_opt_string,
        },
        argv=argv,
    )


if __name__ == "__main__":
    sys.exit(main())
