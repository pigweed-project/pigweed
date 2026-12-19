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
"""Command-line entrypoint for `pw_review`."""

from __future__ import annotations

import argparse
from collections.abc import Callable, Mapping, Sequence
import os
import subprocess
import sys

from pw_review.cli import commands, parser, render
from pw_review.errors import ReviewerError

_HANDLERS: Mapping[
    str, Callable[[argparse.Namespace], commands.CommandResult]
] = {
    "plan": commands.cmd_plan,
    "respond": commands.cmd_respond,
    "verify": commands.cmd_verify,
    "report": commands.cmd_report,
    "lint": commands.cmd_lint,
}


def _single_line(value: object) -> str:
    return " ".join(str(value).split())


def format_error(err: ReviewerError) -> str:
    """Formats `err` in the 3-line machine-readable stderr envelope."""
    lines = [
        f"error: {_single_line(err)}",
        f"code: {_single_line(err.code)}",
    ]
    if err.hint:
        lines.append(f"hint: {_single_line(err.hint)}")
    return "\n".join(lines)


def main(argv: Sequence[str] | None = None) -> int:
    """Runs the `pw_review` command-line interface."""
    try:
        if argv is None and "BUILD_WORKING_DIRECTORY" in os.environ:
            os.chdir(os.environ["BUILD_WORKING_DIRECTORY"])
        args = parser.build_parser().parse_args(argv)
        mode = render.resolve_mode(args.agent)
        result = _HANDLERS[args.command](args)
    except ReviewerError as exc:
        print(format_error(exc), file=sys.stderr)
        return 1
    except subprocess.CalledProcessError as exc:
        detail = exc.stderr.strip() if exc.stderr else str(exc)
        err = ReviewerError(
            f"Git command failed: {detail}",
            code="git_diff_failed",
            hint="verify the Git repository state or pass --patch-file <path>",
        )
        print(format_error(err), file=sys.stderr)
        return 1
    except OSError as exc:
        is_missing = isinstance(exc, FileNotFoundError)
        err = ReviewerError(
            str(exc),
            code="file_not_found" if is_missing else "io_error",
            hint=(
                "verify the file or directory path exists"
                if is_missing
                else "verify path is a readable file and permissions allow"
            ),
        )
        print(format_error(err), file=sys.stderr)
        return 1
    except ValueError as exc:
        err = ReviewerError(
            str(exc),
            code="invalid_input",
            hint="verify input file syntax, schema fields, and paths",
        )
        print(format_error(err), file=sys.stderr)
        return 1

    if mode == render.Mode.HUMAN:
        for warning in result.warnings:
            print(f"warning: {warning}", file=sys.stderr)
    print(
        render.render_result(
            result,
            mode=mode,
            show_all=bool(vars(args).get("all", False)),
        )
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
