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
"""Shared YAML/JSON loading, JSON Schema, and typed input parsing helpers."""

from __future__ import annotations

from collections.abc import Callable, Mapping
from enum import Enum
import json
from typing import Any, TypeVar

from jsonschema import Draft202012Validator  # type: ignore[import-untyped]
import yaml

from pw_review.errors import ReviewerError

_EnumT = TypeVar("_EnumT", bound=Enum)
_ValueT = TypeVar("_ValueT")

NON_EMPTY_STR: dict[str, Any] = {
    "type": "string",
    "minLength": 1,
    "pattern": r"\S",
}


def string_map_schema(
    value_schema: dict[str, Any], *, min_properties: int | None = None
) -> dict[str, Any]:
    """Builds a JSON Schema for a string-keyed object map."""
    schema: dict[str, Any] = {
        "type": "object",
        "propertyNames": {"type": "string"},
        "additionalProperties": value_schema,
    }
    if min_properties is not None:
        schema["minProperties"] = min_properties
    return schema


def validate_schema(
    loaded: Any, validator: Draft202012Validator  # type: ignore[valid-type]
) -> dict[str, Any]:
    """Validates parsed YAML/JSON data against `validator`."""
    errors = sorted(
        validator.iter_errors(loaded),  # type: ignore[attr-defined]
        key=lambda e: [str(part) for part in e.absolute_path],
    )
    if errors:
        details = "; ".join(
            f"{'.'.join(str(p) for p in e.absolute_path) or '<root>'}: "
            f"{e.message}"
            for e in errors
        )
        raise ValueError(f"Schema validation failed at {details}")

    return loaded  # type: ignore[no-any-return]


def load_yaml_text(
    text: str, validator: Draft202012Validator  # type: ignore[valid-type]
) -> dict[str, Any]:
    """Parses YAML text and validates against `validator`."""
    try:
        loaded = yaml.safe_load(text)
    except yaml.YAMLError as err:
        raise ValueError(f"Invalid YAML syntax: {err}") from err
    return validate_schema(loaded, validator)


def load_json_text(
    text: str, validator: Draft202012Validator  # type: ignore[valid-type]
) -> dict[str, Any]:
    """Parses JSON text and validates against `validator`."""
    try:
        loaded = json.loads(text)
    except json.JSONDecodeError as err:
        raise ValueError(f"Invalid JSON syntax: {err}") from err
    return validate_schema(loaded, validator)


def parse_enum(
    enum_cls: type[_EnumT],
    value: str,
    *,
    message: str,
    code: str,
    hint: str,
) -> _EnumT:
    """Parses `value` into `enum_cls` or raises `ReviewerError`."""
    try:
        return enum_cls(value)
    except ValueError as exc:
        raise ReviewerError(message, code=code, hint=hint) from exc


def parse_line_number(raw: Any, *, flag_label: str) -> int:
    """Parses a 1-based new-file line number (allowing single prefix)."""
    try:
        if isinstance(raw, bool):
            raise ValueError("boolean line")
        text = str(raw).strip()
        if text.startswith(("+", "L", "l")):
            text = text[1:]
        line_num = int(text)
        if line_num < 1:
            raise ValueError("line < 1")
    except ValueError as exc:
        raise ReviewerError(
            f"Invalid {flag_label} '{raw}'; must be an integer >= 1.",
            code="invalid_line_number",
            hint="pass a 1-based new-file line number >= 1",
        ) from exc
    return line_num


def parse_unique_keyed_map(
    raw_map: Mapping[str, Any],
    *,
    normalize_key: Callable[[str], str],
    parse_value: Callable[[str, Any], _ValueT],
    duplicate_code: str,
    duplicate_hint: str,
) -> dict[str, _ValueT]:
    """Parses a mapping while rejecting duplicate normalized keys."""
    parsed: dict[str, _ValueT] = {}
    for raw_key, raw_value in raw_map.items():
        key = normalize_key(raw_key)
        if key in parsed:
            raise ReviewerError(
                f"Duplicate key '{key}'.",
                code=duplicate_code,
                hint=duplicate_hint,
            )
        parsed[key] = parse_value(key, raw_value)
    return parsed
