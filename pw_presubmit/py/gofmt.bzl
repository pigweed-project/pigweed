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
"""Starlark rule exposing the gofmt binary from the active rules_go toolchain."""

load("@platforms//host:constraints.bzl", "HOST_CONSTRAINTS")

_GO_TOOLCHAIN = "@io_bazel_rules_go//go:toolchain"

def _gofmt_binary_impl(ctx):
    sdk = ctx.toolchains[_GO_TOOLCHAIN].sdk
    gofmt = None
    for f in sdk.tools.to_list():
        if f.basename in ("gofmt", "gofmt.exe") and f.dirname.endswith("/bin"):
            gofmt = f
            break
    if gofmt == None:
        fail("Could not find gofmt in Go SDK tools")

    out = ctx.actions.declare_file(gofmt.basename)
    ctx.actions.symlink(
        output = out,
        target_file = gofmt,
        is_executable = True,
    )
    return [
        DefaultInfo(
            executable = out,
            files = depset([out]),
            runfiles = ctx.runfiles(files = [out, gofmt]),
        ),
    ]

gofmt_binary = rule(
    implementation = _gofmt_binary_impl,
    doc = "Exposes the gofmt binary from the active rules_go toolchain.",
    executable = True,
    exec_compatible_with = HOST_CONSTRAINTS,
    toolchains = [_GO_TOOLCHAIN],
)
