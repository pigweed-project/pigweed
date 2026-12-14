.. _docs-bazel-ecosystems-toolchains:

====================================
Compiler toolchains (C/C++ and Rust)
====================================
Pigweed manages prebuilt C/C++ (Clang, Arm GCC, Zephyr) and Rust compiler
distributions with ``pw_cxx_toolchain``
(:cs:`pw_toolchain/cc/pw_cxx_toolchain.bzl`) and ``pw_rust``
(:cs:`pw_toolchain/rust/extensions.bzl`). Downstream Bazel projects can use
Pigweed's default compiler pins, select different CIPD tags, register their own
toolchains, or point builds at local compiler directories for offline builds.

This guide is part of Pigweed's :ref:`docs-dependencies-architecture` (see
:ref:`docs-bazel-ecosystems` for other sources,
:ref:`module-pw_toolchain-bazel` for Bazel toolchain setup, and
:ref:`toolchain-versioning` for versioning and rolling policies).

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

---------------------------
Updating toolchain versions
---------------------------
#. Update the toolchain tags in :cs:`MODULE.bazel`:
   ``pw_cxx_toolchain.{llvm,arm_gcc,zephyr_gcc,zephyr_llvm}(cipd_tag = ...)``
   for C/C++ compilers, or ``pw_rust.toolchain(cipd_tag = ...,
   rust_analyzer_cipd_tag = ..., rust_bindgen_cipd_tag = ...)`` for Rust.
#. Refresh ``MODULE.bazel.lock`` with
   ``bazelisk mod deps --lockfile_mode=update`` and test host and MCU targets.

--------------------
Downstream overrides
--------------------
* **Pin a different CIPD tag**: Call ``pw_cxx_toolchain.<variant>(cipd_tag =
  ...)`` or ``pw_rust.toolchain(cipd_tag = ...)`` in your root ``MODULE.bazel``
  to override Pigweed's default tag.
* **Register your own toolchain**: Register your own ``cc_toolchain`` or Rust
  toolchain in your root ``MODULE.bazel``, or point ``CIPD_CACHE_DIR`` at a
  pre-warmed cache for offline builds.
* **Override a toolchain repository locally**: Replace ``llvm_toolchain`` (for
  example, when reusing ``@pigweed//pw_toolchain/host_clang`` on Linux) in your
  root ``MODULE.bazel``:

  .. code-block:: bazel

     new_local_repository = use_repo_rule(
         "@bazel_tools//tools/build_defs/repo:local.bzl",
         "new_local_repository",
     )
     new_local_repository(
         name = "local_llvm_toolchain",
         build_file = "//third_party/toolchains:llvm_clang.BUILD",
         path = "third_party/toolchains/llvm",
     )

     pw_cxx_toolchain = use_extension(
         "@pigweed//pw_toolchain/cc:pw_cxx_toolchain.bzl",
         "pw_cxx_toolchain",
     )
     override_repo(pw_cxx_toolchain, llvm_toolchain = "local_llvm_toolchain")

  Also override ``gcc_arm_none_eabi_toolchain``, ``zephyr_toolchain``,
  ``zephyr_llvm_toolchain``, or ``pw_rust`` repositories if selected by your
  build.
