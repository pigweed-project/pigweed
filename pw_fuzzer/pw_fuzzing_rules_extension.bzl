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
"""Module extension providing a stub @pw_fuzzing_rules for downstream builds.

See https://pigweed.dev/pw_fuzzer/guides/libfuzzer.html for overriding
@pw_fuzzing_rules with @rules_fuzzing.
"""

_CC_DEFS_BZL = '''\
_UNBOUND = """
{label} is a fuzz test, and this build has no fuzzing rules.

To build fuzz tests, add rules_fuzzing to your root MODULE.bazel and bind it
over @pw_fuzzing_rules. See https://pigweed.dev/pw_fuzzer/guides/libfuzzer.html.\
"""

def _unbound_fuzz_target_impl(ctx):
    fail(_UNBOUND.format(label = ctx.label))

# Not a test rule: Bazel reserves names that end in "_test" for those.
_unbound_fuzz_target = rule(implementation = _unbound_fuzz_target_impl)

def cc_fuzz_test(name, visibility = None, **_kwargs):
    _unbound_fuzz_target(
        name = name,
        tags = ["manual"],
        testonly = True,
        visibility = visibility,
    )
'''

def _fuzzing_rules_stub_impl(ctx):
    ctx.file("BUILD.bazel", "")
    ctx.file("fuzzing/BUILD.bazel", "")
    ctx.file("fuzzing/cc_defs.bzl", _CC_DEFS_BZL)

_fuzzing_rules_stub = repository_rule(implementation = _fuzzing_rules_stub_impl)

def _pw_fuzzing_rules_impl(ctx):
    _fuzzing_rules_stub(name = "pw_fuzzing_rules")
    return ctx.extension_metadata(reproducible = True)

pw_fuzzing_rules = module_extension(implementation = _pw_fuzzing_rules_impl)
