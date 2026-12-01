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

"""Bazel rule to generate bt-host's key=value build provenance resource.

Invokes //pw_bluetooth_sapphire/fuchsia/bt_host:generate_build_info to emit
<name>.txt (typically packaged as data/build_info.txt via
fuchsia_package_resource). See generate_build_info.py for the full key=value
schema and complete output examples.
"""

def _pw_bt_host_build_info_impl(ctx):
    out = ctx.actions.declare_file(ctx.label.name + ".txt")

    # The git keys come from stable-status.txt, which participates in action
    # cache invalidation. volatile-status.txt (BUILD_TIMESTAMP) does not, so
    # reading it unconditionally yields a stale timestamp on incremental builds
    # and a different package merkle for identical sources on clean builds.
    # Only consume it when stamping is explicitly requested (--stamp).
    inputs = [ctx.info_file]
    args = ctx.actions.args()
    args.add("--status-file", ctx.info_file)
    if ctx.attr.stamp:
        inputs.append(ctx.version_file)
        args.add("--status-file", ctx.version_file)
    if ctx.file.sdk_manifest != None:
        inputs.append(ctx.file.sdk_manifest)
        args.add("--sdk-manifest", ctx.file.sdk_manifest)
    if ctx.attr.fuchsia_api_level:
        args.add("--fuchsia-api-level", ctx.attr.fuchsia_api_level)
    args.add("--output", out)

    ctx.actions.run(
        executable = ctx.executable._tool,
        arguments = [args],
        inputs = inputs,
        outputs = [out],
        mnemonic = "BtHostBuildInfo",
        progress_message = "Generating bt-host build provenance %s" % out.short_path,
    )
    return [DefaultInfo(files = depset([out]))]

pw_bt_host_build_info = rule(
    doc = """Generates a `<name>.txt` build provenance file for the bt-host package.

    Always passes Bazel's `ctx.info_file` (`stable-status.txt`, populated by
    `//pw_build_info/git_workspace_status_command.sh`) so git provenance is
    present on every build and invalidates cached actions whenever `HEAD`,
    dirty state, branch, upstream, merge-base, or local commits change.
    `BUILD_USER` and `BUILD_HOST` from `stable-status.txt` are ignored by
    `generate_build_info.py` and never emitted.

    Passes `ctx.version_file` (`volatile-status.txt`, for `BUILD_TIMESTAMP`)
    only when `stamp` is `True`. When `stamp` is `False`, the output records
    `build_timestamp=unknown` so incremental builds never carry a stale
    timestamp and clean unstamped builds produce a reproducible package merkle.

    See `generate_build_info.py` for the emitted `key=value` schema and
    complete `build_info.txt` examples.
    """,
    implementation = _pw_bt_host_build_info_impl,
    attrs = {
        "fuchsia_api_level": attr.string(
            default = "unknown",
            doc = "Fuchsia API level recorded under fuchsia_api_level " +
                  "(defaults to \"unknown\").",
        ),
        "sdk_manifest": attr.label(
            allow_single_file = True,
            doc = "Optional @fuchsia_sdk//:meta/manifest.json file whose " +
                  "top-level \"id\" is recorded under fuchsia_sdk_version " +
                  "(emits \"unknown\" when None).",
        ),
        "stamp": attr.bool(
            default = False,
            doc = "True to record BUILD_TIMESTAMP from volatile-status.txt, " +
                  "or False to emit build_timestamp=unknown. Pass a select() " +
                  "on a --stamp config_setting to follow Bazel's --stamp flag.",
        ),
        "_tool": attr.label(
            cfg = "exec",
            default = Label("//pw_bluetooth_sapphire/fuchsia/bt_host:generate_build_info"),
            executable = True,
        ),
    },
)
