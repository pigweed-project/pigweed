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
"""Module extension providing a stub @pw_docs_rules for downstream builds.

See https://pigweed.dev/build/dependency_architecture.html for overriding
@pw_docs_rules with @sphinxdocs.
"""

_SPHINX_DOCS_LIBRARY_BZL = """\
def sphinx_docs_library(name, srcs = None, deps = None, **kwargs):
    kwargs.pop("prefix", None)
    kwargs.pop("strip_prefix", None)
    native.filegroup(name = name, srcs = (srcs or []) + (deps or []), **kwargs)
"""

def _docs_rules_stub_impl(ctx):
    ctx.file("BUILD.bazel", "")
    ctx.file("sphinxdocs/BUILD.bazel", "")
    ctx.file("sphinxdocs/sphinx_docs_library.bzl", _SPHINX_DOCS_LIBRARY_BZL)

_docs_rules_stub = repository_rule(implementation = _docs_rules_stub_impl)

def _pw_docs_rules_impl(ctx):
    _docs_rules_stub(name = "pw_docs_rules")
    return ctx.extension_metadata(reproducible = True)

pw_docs_rules = module_extension(implementation = _pw_docs_rules_impl)
