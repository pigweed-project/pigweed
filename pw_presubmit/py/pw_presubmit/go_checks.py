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
"""Go vulnerability and license presubmit checks.

These checks invoke ``go run`` against pinned scanner versions and query
``proxy.golang.org`` / ``vuln.go.dev`` at runtime, so they require network
access and are registered in ``OTHER_CHECKS`` rather than offline CQ suites.
"""

import shutil
from typing import Sequence

from pw_cli.file_filter import FileFilter
from pw_presubmit import build, presubmit, presubmit_context

GOVULNCHECK_PACKAGE = 'golang.org/x/vuln/cmd/govulncheck@v1.10.0'
GO_LICENSES_PACKAGE = 'github.com/google/go-licenses/v2@v2.0.1'

# Pure-Go packages in the repository that load directly via standard `go`
# tooling without Bazel-generated proto imports or mixed C++ sources.
#
# Coverage gap: `pw_grpc/integration_test.go` and `pw_target_runner/go/...`
# require Bazel-generated proto packages and are excluded here. They are the
# sole importers of `google.golang.org/grpc`, `google.golang.org/grpc/examples`,
# `google.golang.org/protobuf`, and their transitive dependencies
# (`golang.org/x/net`, `golang.org/x/sys`, `golang.org/x/text`,
# `google.golang.org/genproto/googleapis/rpc`), so changes to those packages or
# dependencies pass `GO_FILE_FILTER` without being audited by `govulncheck` or
# `go-licenses`.
# TODO: https://pwbug.dev/589698224 - Close this gap by moving
# `pw_grpc/integration_test.go` into a pure-Go subpackage or scanning
# Bazel-built Go targets (`govulncheck -mode=binary`).
DEFAULT_GO_PACKAGES: tuple[str, ...] = (
    './pw_ghish/...',
    './pw_grpc/gen/...',
)

# Permissive SPDX license identifiers aligned with
# //third_party/crates_io/crates_std/deny.toml (plus BSD-2-Clause for Go).
DEFAULT_ALLOWED_LICENSES: tuple[str, ...] = (
    'Apache-2.0',
    'BSD-2-Clause',
    'BSD-3-Clause',
    'ISC',
    'MIT',
    'Unicode-3.0',
    'Zlib',
)

DEFAULT_BAZEL_GO_TARGET = '@io_bazel_rules_go//go'

GO_FILE_FILTER = FileFilter(
    suffix=('.go',),
    name=(r'go\.mod', r'go\.sum'),
    exclude=(r'\bpw_presubmit/py/pw_presubmit/format/test_data/',),
)


def _run_go_tool(
    ctx: presubmit_context.PresubmitContext,
    go_args: Sequence[str],
    output_filename: str,
    bazel_go_target: str = DEFAULT_BAZEL_GO_TARGET,
) -> None:
    """Runs a `go` subcommand using Bazel's go_sdk or `go` on PATH."""
    ctx.output_dir.mkdir(exist_ok=True, parents=True)

    stdout_path = ctx.output_dir / output_filename

    use_bazel = bool(
        shutil.which(build.BAZEL_EXECUTABLE)
        and (
            (ctx.root / 'MODULE.bazel').is_file()
            or (ctx.root / 'WORKSPACE').is_file()
        )
    )

    if use_bazel:

        def _invoke() -> None:
            with stdout_path.open('w', encoding='utf-8') as stdout:
                build.bazel(
                    ctx,
                    'run',
                    bazel_go_target,
                    '--',
                    *go_args,
                    stdout=stdout,
                )

    elif (go_executable := shutil.which('go')) is not None:

        def _invoke() -> None:
            with stdout_path.open('w', encoding='utf-8') as stdout:
                presubmit.call(
                    go_executable,
                    *go_args,
                    cwd=ctx.root,
                    tee=stdout,
                )

    else:
        msg = (
            'Could not find bazel (in a Bazel workspace) or go on PATH '
            'to run Go checks.'
        )
        ctx.fail(msg)
        raise presubmit.PresubmitFailure(msg)

    try:
        _invoke()
    except presubmit.PresubmitFailure as exc:
        if not ctx.failed:
            output = (
                stdout_path.read_text(
                    encoding='utf-8', errors='replace'
                ).strip()
                if stdout_path.is_file()
                else ''
            )
            ctx.fail(output or f'Go check failed (see {stdout_path})')
        raise presubmit.PresubmitFailure(
            f'Go check failed (see {stdout_path})'
        ) from exc


def vulncheck_presubmit_check(
    packages: Sequence[str] = DEFAULT_GO_PACKAGES,
    tool_package: str = GOVULNCHECK_PACKAGE,
    bazel_go_target: str = DEFAULT_BAZEL_GO_TARGET,
) -> presubmit.Check:
    """Creates a presubmit check that runs `govulncheck` on Go packages.

    Args:
        packages: Non-empty Go package patterns to scan.
        tool_package: Pinned `govulncheck` package@version to execute via
            `go run`.
        bazel_go_target: Bazel Go binary target used when running in a Bazel
            workspace.

    Raises:
        ValueError: If `packages` is empty.
    """
    if not packages:
        raise ValueError('packages must not be empty')

    @presubmit.filter_paths(file_filter=GO_FILE_FILTER)
    @presubmit.check(name='go_vulncheck')
    def _go_vulncheck(ctx: presubmit_context.PresubmitContext) -> None:
        """Runs govulncheck to detect known vulnerabilities in Go deps."""
        _run_go_tool(
            ctx,
            ['run', tool_package, '-test', *packages],
            'govulncheck.stdout',
            bazel_go_target=bazel_go_target,
        )

    return _go_vulncheck


def licenses_presubmit_check(
    packages: Sequence[str] = DEFAULT_GO_PACKAGES,
    allowed_licenses: Sequence[str] = DEFAULT_ALLOWED_LICENSES,
    tool_package: str = GO_LICENSES_PACKAGE,
    bazel_go_target: str = DEFAULT_BAZEL_GO_TARGET,
) -> presubmit.Check:
    """Creates a presubmit check that runs `go-licenses check` on Go packages.

    Args:
        packages: Non-empty Go package patterns to inspect.
        allowed_licenses: Non-empty permitted SPDX license identifiers.
        tool_package: Pinned `go-licenses` package@version to execute via
            `go run`.
        bazel_go_target: Bazel Go binary target used when running in a Bazel
            workspace.

    Raises:
        ValueError: If `packages` or `allowed_licenses` is empty.
    """
    if not packages:
        raise ValueError('packages must not be empty')
    if not allowed_licenses:
        raise ValueError('allowed_licenses must not be empty')

    @presubmit.filter_paths(file_filter=GO_FILE_FILTER)
    @presubmit.check(name='go_licenses')
    def _go_licenses(ctx: presubmit_context.PresubmitContext) -> None:
        """Verifies Go dependency licenses against the allowed SPDX list."""
        _run_go_tool(
            ctx,
            [
                'run',
                tool_package,
                'check',
                '--include_tests',
                f'--allowed_licenses={",".join(allowed_licenses)}',
                *packages,
            ],
            'go_licenses.stdout',
            bazel_go_target=bazel_go_target,
        )

    return _go_licenses


go_vulncheck = vulncheck_presubmit_check()
go_licenses = licenses_presubmit_check()
