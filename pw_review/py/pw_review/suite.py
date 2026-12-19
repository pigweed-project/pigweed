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
"""YAML review suite schema and loader."""

from __future__ import annotations

from collections.abc import Mapping, Sequence
from dataclasses import dataclass, replace
from enum import Enum
import functools
import itertools
import os
from pathlib import Path
import re
from typing import Any

from jsonschema import Draft202012Validator  # type: ignore[import-untyped]
import pathspec

from pw_review import validation


class Severity(str, Enum):
    """Severity tier for a code-review rule or finding."""

    BLOCKING = "blocking"
    SHOULD_FIX = "should-fix"
    NIT = "nit"

    @property
    def rank(self) -> int:
        """Ordering key used when deduplicating findings on the same line."""
        return {
            Severity.BLOCKING: 3,
            Severity.SHOULD_FIX: 2,
            Severity.NIT: 1,
        }[self]


class Category(str, Enum):
    """Domain category for a code-review rule."""

    BUG = "bug"
    SIZE = "size"
    API = "api"
    TEST = "test"
    BUILD = "build"
    SEC = "sec"
    DOCS = "docs"
    STYLE = "style"


class RiskLevel(str, Enum):
    """Risk level for a change or rule."""

    NOT_APPLICABLE = "na"
    LOW = "low"
    MEDIUM = "medium"
    HIGH = "high"

    @property
    def rank(self) -> int:
        """Ordering key used when aggregating risk levels across rules."""
        return {
            RiskLevel.NOT_APPLICABLE: 0,
            RiskLevel.LOW: 1,
            RiskLevel.MEDIUM: 2,
            RiskLevel.HIGH: 3,
        }[self]


class RiskClass(str, Enum):
    """Engineering risk category for a rule."""

    SEC = "sec"
    DATA = "data"
    EMB = "emb"
    API = "api"
    OPS = "ops"
    REL = "rel"
    GOV = "gov"


# Matches kebab-case identifiers such as "pw-cpp-core" or "no-silent-failures".
_SLUG_RE = r"^[a-z0-9]+(?:-[a-z0-9]+)*$"
SLUG_RE = re.compile(_SLUG_RE)
# Matches qualified "<suite_id>/<rule_id>" references such as
# "pw-cpp-core/no-silent-failures".
_RULE_REF_RE = r"^[a-z0-9]+(?:-[a-z0-9]+)*/[a-z0-9]+(?:-[a-z0-9]+)*$"
# Repository-relative directory holding global catalog review suites.
GLOBAL_SUITES_REL_DIR = Path("pw_review/suites")
# Suite IDs reserved for internal run-directory artifacts (`verifier.*`).
RESERVED_SUITE_IDS: frozenset[str] = frozenset({"verifier"})
_STR_LIST_SCHEMA: dict[str, Any] = {
    "type": "array",
    "items": validation.NON_EMPTY_STR,
    "minItems": 1,
}
_INHERITED_ATTR_PROPERTIES: dict[str, Any] = {
    "severity": {"type": "string", "enum": [s.value for s in Severity]},
    "category": {"type": "string", "enum": [c.value for c in Category]},
    "risk_class": {"type": "string", "enum": [c.value for c in RiskClass]},
    "subtractive": {"type": "boolean"},
    "doc": {"type": "string", "pattern": r"^https?://"},
    "scope": _STR_LIST_SCHEMA,
    "exclude": _STR_LIST_SCHEMA,
}

_RULE_JSON_SCHEMA: dict[str, Any] = {
    "type": "object",
    "required": ["id", "title", "guidance"],
    "additionalProperties": False,
    "properties": {
        **_INHERITED_ATTR_PROPERTIES,
        "id": {"type": "string", "pattern": _SLUG_RE},
        "title": {"type": "string", "minLength": 5},
        "guidance": {"type": "string", "minLength": 20},
        "quote": {"type": "string", "minLength": 15},
        "invariant": {"type": "string", "minLength": 15},
        "rubric": {
            "type": "object",
            "required": ["na", "high"],
            "additionalProperties": False,
            "properties": {
                "na": {"type": "string", "minLength": 15},
                "low": {"type": "string", "minLength": 15},
                "medium": {"type": "string", "minLength": 15},
                "high": {"type": "string", "minLength": 15},
            },
        },
        "triggers": _STR_LIST_SCHEMA,
        "overrides": {
            "type": "array",
            "items": {"type": "string", "pattern": _RULE_REF_RE},
            "minItems": 1,
        },
    },
}

_SECTION_JSON_SCHEMA: dict[str, Any] = {
    "type": "object",
    "required": ["title", "rules"],
    "additionalProperties": False,
    "properties": {
        **_INHERITED_ATTR_PROPERTIES,
        "title": {"type": "string", "minLength": 1},
        "overview": {"type": "string"},
        "rules": {
            "type": "array",
            "minItems": 1,
            "items": _RULE_JSON_SCHEMA,
        },
    },
}

_SUITE_JSON_SCHEMA: dict[str, Any] = {
    "type": "object",
    "required": ["schema_version", "suite_id", "title", "scope", "sections"],
    "additionalProperties": False,
    "properties": {
        **_INHERITED_ATTR_PROPERTIES,
        "schema_version": {"type": "integer", "const": 1},
        "suite_id": {"type": "string", "pattern": _SLUG_RE},
        "title": {"type": "string", "minLength": 1},
        "overview": {"type": "string"},
        "risk": {
            "type": "object",
            "additionalProperties": False,
            "properties": {
                "min_risk": {
                    "type": "string",
                    "enum": [
                        RiskLevel.LOW.value,
                        RiskLevel.MEDIUM.value,
                        RiskLevel.HIGH.value,
                    ],
                },
                "hard_block_globs": _STR_LIST_SCHEMA,
                "owners": _STR_LIST_SCHEMA,
            },
        },
        "sections": {
            "type": "array",
            "minItems": 1,
            "items": _SECTION_JSON_SCHEMA,
        },
    },
}

_SUITE_VALIDATOR = Draft202012Validator(_SUITE_JSON_SCHEMA)


class GlobMatcher:
    """Matches file paths against include and exclude glob patterns."""

    def __init__(
        self, include: Sequence[str], exclude: Sequence[str] = ()
    ) -> None:
        self._include_spec = pathspec.PathSpec.from_lines(
            "gitwildmatch", include
        )
        self._exclude_spec = pathspec.PathSpec.from_lines(
            "gitwildmatch", exclude
        )

    def matches(self, rel_path: str) -> bool:
        """Returns True if `rel_path` matches `include` and not `exclude`."""
        return self._include_spec.match_file(
            rel_path
        ) and not self._exclude_spec.match_file(rel_path)


@functools.lru_cache(maxsize=512)
def _glob_matcher(
    include: tuple[str, ...], exclude: tuple[str, ...] = ()
) -> GlobMatcher:
    return GlobMatcher(include, exclude)


def _matches_path(
    rel_path: str, include: tuple[str, ...], exclude: tuple[str, ...] = ()
) -> bool:
    return _glob_matcher(include, exclude).matches(rel_path)


@functools.lru_cache(maxsize=512)
def compile_trigger_pattern(triggers: tuple[str, ...]) -> re.Pattern[str]:
    """Compiles trigger regex patterns into a single combined regex."""
    if not triggers:
        raise ValueError("triggers must not be empty")
    try:
        return re.compile("|".join(f"(?:{t})" for t in triggers), re.MULTILINE)
    except re.error as err:
        raise ValueError(f"Invalid trigger regex: {err}") from err


@dataclass(frozen=True)
class RiskPolicy:
    """Suite-level risk policy (`risk:` block in `RISK.yaml`)."""

    min_risk: RiskLevel = RiskLevel.LOW
    hard_block_globs: tuple[str, ...] = ()
    owners: tuple[str, ...] = ()
    scope: tuple[str, ...] = ()
    exclude: tuple[str, ...] = ()

    @classmethod
    def from_dict(cls, data: Mapping[str, Any]) -> RiskPolicy:
        """Constructs a `RiskPolicy` from a raw YAML or JSON mapping."""
        return cls(
            min_risk=RiskLevel(data.get("min_risk", RiskLevel.LOW.value)),
            hard_block_globs=tuple(data.get("hard_block_globs", ())),
            owners=tuple(data.get("owners", ())),
            scope=tuple(data.get("scope", ())),
            exclude=tuple(data.get("exclude", ())),
        )


@dataclass(frozen=True)
class RiskRubric:
    """Rule-level risk grading criteria (`rubric:` block in `RISK.yaml`)."""

    na: str
    high: str
    low: str = ""
    medium: str = ""

    @property
    def is_binary(self) -> bool:
        """True when only `na` and `high` are defined (non-NA -> HIGH)."""
        return not self.low and not self.medium

    @classmethod
    def from_dict(cls, data: Mapping[str, Any]) -> RiskRubric:
        """Constructs a `RiskRubric` from a raw YAML or JSON mapping."""
        return cls(
            na=data["na"].strip(),
            high=data["high"].strip(),
            low=data.get("low", "").strip(),
            medium=data.get("medium", "").strip(),
        )


# Why: flat domain dataclass representing a resolved review rule with
# inherited attributes.
# pylint: disable=too-many-instance-attributes
@dataclass(frozen=True)
class Rule:
    """A single code-review rule within a suite section."""

    id: str
    suite_id: str = ""
    section_title: str = ""
    section_overview: str = ""
    title: str = ""
    guidance: str = ""
    severity: Severity = Severity.SHOULD_FIX
    category: Category = Category.STYLE
    subtractive: bool = False
    doc: str = ""
    quote: str = ""
    scope: tuple[str, ...] = ("**/*",)
    exclude: tuple[str, ...] = ()
    triggers: tuple[str, ...] = ()
    overrides: tuple[str, ...] = ()
    suite_scope: tuple[str, ...] = ()
    risk_class: RiskClass | None = None
    invariant: str = ""
    rubric: RiskRubric | None = None

    @property
    def rule_id(self) -> str:
        """Returns the qualified `<suite_id>/<id>` rule identifier."""
        return f"{self.suite_id}/{self.id}" if self.suite_id else self.id

    @property
    def is_risk_rule(self) -> bool:
        """Returns True if this rule carries a risk rubric or risk class."""
        return self.rubric is not None or self.risk_class is not None

    def matches_path(self, rel_path: str) -> bool:
        """Returns True if rel_path is within suite_scope and matches scope."""
        if self.suite_scope and not _matches_path(rel_path, self.suite_scope):
            return False
        return _matches_path(rel_path, self.scope, self.exclude)

    def matches_changed_text(self, changed_text: str) -> bool:
        """Returns True if triggers is empty or matches changed_text."""
        if not self.triggers:
            return True
        return bool(compile_trigger_pattern(self.triggers).search(changed_text))

    @classmethod
    def from_dict(cls, data: Mapping[str, Any]) -> Rule:
        """Constructs a `Rule` from a raw YAML or JSON mapping."""
        subtractive = data.get("subtractive", False)
        if not isinstance(subtractive, bool):
            raise ValueError(
                f"Rule field 'subtractive' must be a bool, got {subtractive!r}"
            )
        return cls(
            id=data["id"],
            suite_id=data.get("suite_id", ""),
            section_title=data.get("section_title", ""),
            section_overview=data.get("section_overview", ""),
            title=data.get("title", ""),
            guidance=data.get("guidance", ""),
            severity=Severity(data.get("severity", Severity.SHOULD_FIX.value)),
            category=Category(data.get("category", Category.STYLE.value)),
            subtractive=subtractive,
            doc=data.get("doc", ""),
            quote=data.get("quote", ""),
            scope=_require_str_tuple(data.get("scope", ("**/*",)), "scope"),
            exclude=_require_str_tuple(data.get("exclude", ()), "exclude"),
            triggers=_require_str_tuple(data.get("triggers", ()), "triggers"),
            suite_scope=_require_str_tuple(
                data.get("suite_scope", ()), "suite_scope"
            ),
            overrides=_require_str_tuple(
                data.get("overrides", ()), "overrides"
            ),
            risk_class=(
                RiskClass(data["risk_class"])
                if data.get("risk_class") is not None
                else None
            ),
            invariant=data.get("invariant", ""),
            rubric=(
                RiskRubric.from_dict(data["rubric"])
                if data.get("rubric") is not None
                else None
            ),
        )


def _require_str_tuple(value: Any, field_name: str) -> tuple[str, ...]:
    if isinstance(value, (str, bytes)) or not isinstance(value, Sequence):
        raise ValueError(
            f"Rule field '{field_name}' must be a sequence of strings"
        )
    result: list[str] = []
    for item in value:
        if not isinstance(item, str):
            raise ValueError(
                f"Rule field '{field_name}' entries must be strings"
            )
        result.append(item)
    return tuple(result)


@dataclass(frozen=True)
class Section:
    """A logical group of rules sharing overview context and defaults."""

    title: str
    overview: str = ""
    rules: tuple[Rule, ...] = ()


@dataclass(frozen=True)
class Suite:
    """A parsed review suite loaded from a YAML file."""

    schema_version: int = 1
    suite_id: str = ""
    title: str = ""
    overview: str = ""
    scope: tuple[str, ...] = ()
    exclude: tuple[str, ...] = ()
    sections: tuple[Section, ...] = ()
    risk: RiskPolicy | None = None

    @property
    def rules(self) -> tuple[Rule, ...]:
        """Returns all rules across sections in declaration order."""
        return tuple(
            itertools.chain.from_iterable(sec.rules for sec in self.sections)
        )


def _merge_excludes(
    parent_exclude: tuple[str, ...], child_exclude: Sequence[str]
) -> tuple[str, ...]:
    return tuple(dict.fromkeys((*parent_exclude, *child_exclude)))


def _root_glob(glob: str, rel_dir: str) -> str:
    cleaned = glob.strip().removeprefix("./")
    if (
        not cleaned
        or cleaned.startswith(("/", "!"))
        or ".." in Path(cleaned).parts
    ):
        raise ValueError(
            f"Invalid local suite glob {glob!r} under '{rel_dir}': "
            "must be a relative path without leading '/', '!', or '..'"
        )
    if cleaned == rel_dir or cleaned.startswith(f"{rel_dir}/"):
        return cleaned
    return f"{rel_dir}/{cleaned}"


def _root_globs(globs: Sequence[str], rel_dir: str) -> tuple[str, ...]:
    if not rel_dir:
        return tuple(globs)
    return tuple(_root_glob(g, rel_dir) for g in globs)


def _build_rule(
    *,
    raw: Mapping[str, Any],
    sec_raw: Mapping[str, Any],
    rule_raw: Mapping[str, Any],
    sec_scope: tuple[str, ...],
    sec_exclude: tuple[str, ...],
    suite_scope: tuple[str, ...],
    rel_dir: str,
) -> Rule:
    r_scope = (
        _root_globs(rule_raw["scope"], rel_dir)
        if "scope" in rule_raw
        else sec_scope
    )
    r_exclude = _merge_excludes(
        sec_exclude, _root_globs(rule_raw.get("exclude", ()), rel_dir)
    )
    merged = {**raw, **sec_raw, **rule_raw}
    rule = Rule.from_dict(
        {
            **merged,
            "section_title": str(sec_raw["title"]).strip(),
            "section_overview": str(sec_raw.get("overview", "")).strip(),
            "title": str(rule_raw["title"]).strip(),
            "guidance": str(rule_raw["guidance"]).strip(),
            "doc": str(merged.get("doc", "")).strip(),
            "quote": str(rule_raw.get("quote", "")).strip(),
            "invariant": str(rule_raw.get("invariant", "")).strip(),
            "scope": r_scope,
            "exclude": r_exclude,
            "suite_scope": suite_scope,
        }
    )
    if rule.triggers:
        compile_trigger_pattern(rule.triggers)
    if rule.rule_id in rule.overrides:
        raise ValueError(f"Rule '{rule.rule_id}' cannot override itself")
    return rule


def load_suite_from_text(
    text: str,
    *,
    rel_dir: str = "",
) -> Suite:
    """Parses and validates a review suite from a YAML string."""
    raw = validation.load_yaml_text(text, _SUITE_VALIDATOR)
    suite_id = str(raw["suite_id"])
    if suite_id in RESERVED_SUITE_IDS:
        raise ValueError(
            f"Suite ID '{suite_id}' is reserved for internal run artifacts"
        )
    suite_scope = _root_globs(raw["scope"], rel_dir)
    suite_exclude = _root_globs(raw.get("exclude", ()), rel_dir)
    risk_raw = raw.get("risk")
    risk_policy = (
        RiskPolicy.from_dict(
            {
                **risk_raw,
                "hard_block_globs": _root_globs(
                    risk_raw.get("hard_block_globs", ()), rel_dir
                ),
                "scope": suite_scope,
                "exclude": suite_exclude,
            }
        )
        if risk_raw is not None
        else None
    )

    seen_rule_ids: set[str] = set()
    sections: list[Section] = []
    for sec_raw in raw["sections"]:
        sec_scope = (
            _root_globs(sec_raw["scope"], rel_dir)
            if "scope" in sec_raw
            else suite_scope
        )
        sec_exclude = _merge_excludes(
            suite_exclude, _root_globs(sec_raw.get("exclude", ()), rel_dir)
        )

        rules: list[Rule] = []
        for rule_raw in sec_raw["rules"]:
            rule = _build_rule(
                raw=raw,
                sec_raw=sec_raw,
                rule_raw=rule_raw,
                sec_scope=sec_scope,
                sec_exclude=sec_exclude,
                suite_scope=suite_scope,
                rel_dir=rel_dir,
            )
            if rule.rule_id in seen_rule_ids:
                raise ValueError(f"Duplicate rule_id: {rule.rule_id}")
            seen_rule_ids.add(rule.rule_id)
            rules.append(rule)

        sections.append(
            Section(
                title=str(sec_raw["title"]).strip(),
                overview=str(sec_raw.get("overview", "")).strip(),
                rules=tuple(rules),
            )
        )

    return Suite(
        schema_version=int(raw["schema_version"]),
        suite_id=suite_id,
        title=str(raw["title"]).strip(),
        overview=str(raw.get("overview", "")).strip(),
        scope=suite_scope,
        exclude=suite_exclude,
        sections=tuple(sections),
        risk=risk_policy,
    )


def _relative_suite_dir(path: Path, repo_root: Path) -> Path | None:
    """Returns `path.parent` relative to `repo_root`, or None if outside."""
    parent_resolved = path.parent.resolve()
    root_resolved = repo_root.resolve()
    if parent_resolved.is_relative_to(root_resolved):
        return parent_resolved.relative_to(root_resolved)
    # Fall back to unresolved paths so Bazel runfiles leaf symlinks pointing
    # outside `repo_root` still root relative to their logical runfiles path.
    parent_abs = Path(os.path.abspath(path)).parent
    root_abs = Path(os.path.abspath(repo_root))
    if parent_abs.is_relative_to(root_abs):
        return parent_abs.relative_to(root_abs)
    return None


def _is_in_global_suites_dir(path: Path, repo_root: Path) -> bool:
    return _relative_suite_dir(path, repo_root) == GLOBAL_SUITES_REL_DIR


def load_suite(
    path: Path,
    *,
    repo_root: Path | None = None,
    root_globs: bool = True,
) -> Suite:
    """Loads and validates a review suite from a YAML file.

    Args:
        path: Path to the review suite YAML file.
        repo_root: Optional repository root for rooting local suite globs.
        root_globs: When True and `repo_root` is provided, roots relative
            scope and exclude globs to `path.parent` relative to `repo_root`.
    """
    rel_dir = ""
    if root_globs and repo_root is not None:
        rel_path = _relative_suite_dir(path, repo_root)
        if rel_path is None:
            raise ValueError(
                f"Suite path {path} is outside repo_root {repo_root}"
            )
        rel = rel_path.as_posix()
        if rel != ".":
            rel_dir = rel
    try:
        return load_suite_from_text(
            path.read_text(encoding="utf-8"),
            rel_dir=rel_dir,
        )
    except ValueError as err:
        raise ValueError(f"{path}: {err}") from err


def _is_unrestricted_rule(rule: Rule) -> bool:
    return (
        rule.scope == ("**/*",)
        and rule.suite_scope == ("**/*",)
        and not rule.exclude
    )


def load_suite_catalog(
    suite_paths: Sequence[Path],
    *,
    repo_root: Path | None = None,
) -> list[Suite]:
    """Loads suites, validates overrides, and prunes global overrides."""
    suites: list[Suite] = []
    seen_suite_ids: set[str] = set()
    for path in suite_paths:
        suite = load_suite(
            path,
            repo_root=repo_root,
            root_globs=(
                repo_root is not None
                and not _is_in_global_suites_dir(path, repo_root)
            ),
        )
        if suite.suite_id in seen_suite_ids:
            raise ValueError(f"Duplicate suite_id: {suite.suite_id}")
        seen_suite_ids.add(suite.suite_id)
        suites.append(suite)

    rules_by_id: dict[str, Rule] = {}
    overridden_ids: set[str] = set()
    global_overridden_ids: set[str] = set()
    for suite in suites:
        for rule in suite.rules:
            rules_by_id[rule.rule_id] = rule
            overridden_ids.update(rule.overrides)
            if _is_unrestricted_rule(rule):
                global_overridden_ids.update(rule.overrides)

    if unknown := overridden_ids - rules_by_id.keys():
        raise ValueError(
            f"Unknown override target(s): {', '.join(sorted(unknown))}"
        )
    # Walk the override graph from each rule to reject cycles (A -> B -> A)
    # before pruning; unrestricted global overrides are pruned here while
    # scoped overrides are resolved per file during planning.
    for rid, rule in rules_by_id.items():
        seen = {rid}
        frontier = list(rule.overrides)
        while frontier:
            target = frontier.pop()
            if target == rid:
                raise ValueError(f"Circular override involving '{rid}'")
            if target not in seen:
                seen.add(target)
                frontier.extend(rules_by_id[target].overrides)
    if not global_overridden_ids:
        return suites

    pruned_suites: list[Suite] = []
    for suite in suites:
        kept_sections: list[Section] = []
        for sec in suite.sections:
            kept_rules = tuple(
                r for r in sec.rules if r.rule_id not in global_overridden_ids
            )
            if kept_rules:
                kept_sections.append(replace(sec, rules=kept_rules))
        pruned_suites.append(replace(suite, sections=tuple(kept_sections)))
    return pruned_suites
