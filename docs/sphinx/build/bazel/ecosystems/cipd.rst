.. _docs-bazel-ecosystems-cipd:

========================
Prebuilt binaries (CIPD)
========================
Pigweed manages prebuilt sysroots and host tools (such as ``bloaty`` and Linux
sysroots) from Chromium's `CIPD
<https://chromium.googlesource.com/infra/luci/luci-go/+/HEAD/cipd>`__ binary
package service with the ``cipd`` module extension
(:cs:`pw_env_setup/bazel/cipd/defs.bzl`). Downstream Bazel projects can build
offline using a pre-warmed CIPD cache or replace individual CIPD repositories
with local binaries.

This guide is part of Pigweed's :ref:`docs-dependencies-architecture` (see
:ref:`docs-bazel-ecosystems` for other sources,
:ref:`module-pw_env_setup-bazel-cipd` for the full ``cipd`` extension API and
``@cipd_resolution//:show`` debugging, and
:ref:`docs-bazel-ecosystems-toolchains` for C/C++ and Rust compiler
toolchains).

.. list-table:: Supported capabilities (:ref:`definitions <docs-bazel-ecosystems-rubric>`)
   :header-rows: 1

   * - Capability
     - Supported
   * - Cryptographic checksums
     - :bdg-success:`Yes`
   * - Transitive dependency inventory
     - :bdg-success:`Yes`
   * - Local mirror
     - :bdg-danger:`No`
   * - Offline builds
     - :bdg-success:`Yes`
   * - Bring your own versions
     - :bdg-success:`Yes`

---------------------------------------
Adding, updating, and removing packages
---------------------------------------
#. Choose ``cipd_ext`` in :cs:`MODULE.bazel` (and update
   ``_ALLOWED_NON_DEV_CIPD_REPOS`` in
   :cs:`pw_build/py/module_bazel_leak_test.py`) for consumer packages, or
   ``cipd_dev_ext`` in :cs:`bazel/dev.MODULE.bazel` for contributor tools.
#. Add, update, or remove the ``require(name = "pigweed.<name>", packages =
   {...})`` call pinned to a SHA-256 instance ID with
   `SLSA <https://slsa.dev/>`__ provenance.
#. Refresh ``MODULE.bazel.lock`` with
   ``bazelisk mod deps --lockfile_mode=update`` and test affected targets.

--------------------
Downstream overrides
--------------------
* **Use a pre-warmed CIPD cache**: Point ``CIPD_CACHE_DIR`` at a local cache
  for offline builds.
* **Override CIPD repositories locally**: Replace active CIPD repositories in
  your root ``MODULE.bazel`` (for example, ``pigweed.linux_sysroot`` or
  ``pigweed.bloaty``):

  .. code-block:: bazel

     new_local_repository = use_repo_rule(
         "@bazel_tools//tools/build_defs/repo:local.bzl",
         "new_local_repository",
     )
     new_local_repository(
         name = "local_linux_sysroot",
         build_file = "//third_party/toolchains:linux_sysroot.BUILD",
         path = "third_party/toolchains/sysroot",
     )

     cipd_ext = use_extension(
         "@pigweed//pw_env_setup/bazel/cipd:defs.bzl",
         "cipd",
     )
     override_repo(cipd_ext, **{"pigweed.linux_sysroot": "local_linux_sysroot"})
