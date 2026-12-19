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
"""Argument parser definition for `pw_review.cli`."""

from __future__ import annotations

import argparse
from pathlib import Path
from typing import NoReturn

from pw_review.errors import ReviewerError


class _ArgumentParser(argparse.ArgumentParser):
    """ArgumentParser that raises `ReviewerError` instead of exiting."""

    def error(self, message: str) -> NoReturn:
        raise ReviewerError(
            message,
            code="invalid_arguments",
            hint=" ".join(self.format_usage().split()),
        )


def build_parser() -> _ArgumentParser:
    """Constructs the top-level CLI parser for `pw_review`."""
    parser = _ArgumentParser(
        prog="pw_review",
        description=(
            "Command-line interface (`plan`, `respond`, `verify`, `report`, "
            "`lint`)."
        ),
    )
    parser.add_argument(
        "--agent",
        action="store_true",
        default=False,
        help="Emit compact key-value front-matter and sections for agents.",
    )
    common = _ArgumentParser(add_help=False)
    common.add_argument(
        "--agent",
        action="store_true",
        default=argparse.SUPPRESS,
        help="Emit compact key-value front-matter and sections for agents.",
    )
    unfold = _ArgumentParser(add_help=False)
    unfold.add_argument(
        "--all",
        action="store_true",
        help="Unfold complete checklist items, suppressed findings, and rules.",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_plan = sub.add_parser(
        "plan",
        parents=[common, unfold],
        help="Generate review prompts and manifest.",
    )
    p_plan.add_argument(
        "--patch-file",
        type=Path,
        default=None,
        help=(
            "Unified diff file to review "
            "(--repo-root must match the patch's tree)."
        ),
    )
    p_plan.add_argument(
        "--out-dir",
        type=Path,
        default=None,
        help=(
            "Fresh directory for prompts and manifest "
            "(auto-created if omitted)."
        ),
    )
    p_plan.add_argument(
        "--commit-message-file",
        type=Path,
        default=None,
        help="File with commit message text to include in prompts.",
    )
    p_plan.add_argument(
        "--repo-root",
        type=Path,
        default=None,
        help="Repository root directory (defaults to enclosing Git checkout).",
    )
    p_plan.add_argument(
        "--base-ref",
        default=None,
        help="Git base revision to diff against (defaults to origin/main).",
    )

    p_resp = sub.add_parser(
        "respond",
        parents=[common],
        help="Write and validate a suite response JSON file.",
    )
    p_resp.add_argument(
        "--out-dir",
        type=Path,
        required=True,
        help="Review run directory created by plan.",
    )
    p_resp.add_argument(
        "--prompt-id",
        required=True,
        help="Planned suite prompt ID to record.",
    )
    p_resp.add_argument(
        "--input",
        type=str,
        default=None,
        help="Path to YAML/JSON response payload, or '-' for stdin.",
    )
    p_resp.add_argument(
        "--pass",
        dest="pass_all",
        action="store_true",
        help="Record all assigned rules as PASS with no findings.",
    )

    p_ver = sub.add_parser(
        "verify",
        parents=[common],
        help="Write and validate finding verifier verdicts.",
    )
    p_ver.add_argument(
        "--out-dir",
        type=Path,
        required=True,
        help="Review run directory created by plan.",
    )
    p_ver.add_argument(
        "--input",
        type=str,
        required=True,
        help="Path to YAML/JSON verifier verdicts payload, or '-' for stdin.",
    )

    p_rep = sub.add_parser(
        "report",
        parents=[common, unfold],
        help="Build report.json and report.md from responses.",
    )
    p_rep.add_argument(
        "--out-dir",
        type=Path,
        required=True,
        help="Review run directory created by plan.",
    )

    p_lint = sub.add_parser(
        "lint",
        parents=[common, unfold],
        help="Validate review suite files.",
    )
    p_lint.add_argument(
        "paths",
        nargs="+",
        type=Path,
        help="Suite or policy YAML file path(s) to validate.",
    )
    p_lint.add_argument(
        "--repo-root",
        type=Path,
        default=None,
        help="Repository root directory for resolving local suite scopes.",
    )

    return parser
