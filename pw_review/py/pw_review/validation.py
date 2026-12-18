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
"""Shared YAML/JSON loading and JSON Schema validation helpers."""

from __future__ import annotations

import json
from typing import Any

from jsonschema import Draft202012Validator  # type: ignore[import-untyped]
import yaml

NON_EMPTY_STR: dict[str, Any] = {
    "type": "string",
    "minLength": 1,
    "pattern": r"\S",
}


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
