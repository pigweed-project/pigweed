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
"""Rule to collect Python wheel files for a specific Python version."""

_PYTHON_VERSION_FLAG = str(
    Label("@rules_python//python/config_settings:python_version"),
)

def _python_version_transition_impl(_settings, attr):
    return {_PYTHON_VERSION_FLAG: attr.python_version}

_python_version_transition = transition(
    implementation = _python_version_transition_impl,
    inputs = [],
    outputs = [_PYTHON_VERSION_FLAG],
)

def _python_wheels_impl(ctx):
    return [
        DefaultInfo(
            files = depset(
                transitive = [src[DefaultInfo].files for src in ctx.attr.srcs],
            ),
        ),
    ]

python_wheels = rule(
    doc = (
        "Collects Python wheel files for a specific Python version using a " +
        "Starlark transition so top-level build flags remain unchanged."
    ),
    implementation = _python_wheels_impl,
    cfg = _python_version_transition,
    attrs = {
        "python_version": attr.string(
            doc = "Target Python major.minor version (e.g. '3.11').",
            mandatory = True,
        ),
        "srcs": attr.label_list(
            doc = "Wheel file targets (e.g. all_whl_requirements) to collect.",
            allow_files = [".whl"],
            mandatory = True,
        ),
    },
)
