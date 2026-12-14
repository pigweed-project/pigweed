.. _docs-bazel-ecosystems-runtimes-sdks:

=================================
Prebuilt runtimes and vendor SDKs
=================================
Pigweed manages rule-downloaded language runtimes (``python.toolchain``,
``go_sdk``, ``remotejdk``, and prebuilt ``protoc``) alongside silicon hardware
abstraction layers (HALs) and vendor SDKs. Downstream Bazel
projects can mirror runtime downloads, pin custom Python interpreters, or
substitute their own vendor SDK repositories without modifying Pigweed.

This guide is part of Pigweed's :ref:`docs-dependencies-architecture` (see
:ref:`docs-bazel-ecosystems` for all package and toolchain sources).

.. list-table:: Supported capabilities (:ref:`definitions <docs-bazel-ecosystems-rubric>`)
   :header-rows: 1

   * - Capability
     - Supported
   * - Cryptographic checksums
     - :bdg-success:`Yes`
   * - Transitive dependency inventory
     - :bdg-success:`Yes`
   * - Local mirror
     - :bdg-success:`Yes`
   * - Offline builds
     - :bdg-success:`Yes`
   * - Bring your own versions
     - :bdg-success:`Yes`

------------------------------------------------
Adding, updating, and removing runtimes and SDKs
------------------------------------------------
#. Declare upstream-only runtimes and dev SDKs (such as Fuchsia) in
   :cs:`bazel/dev.MODULE.bazel` with ``dev_dependency = True``, or consumer
   HALs and SDKs in :cs:`MODULE.bazel` (updating allowlists in
   :cs:`pw_build/py/module_bazel_leak_test.py`).
#. Expose swappable SDKs behind an overridable module extension configured in
   :cs:`bazel/resolve.MODULE.bazel`.
#. Refresh ``MODULE.bazel.lock`` with
   ``bazelisk mod deps --lockfile_mode=update`` and test affected targets.

--------------------------------
Downstream overrides and mirrors
--------------------------------
* **Mirror runtime downloads or pin Python interpreters**: Redirect hosts such
  as ``releases.astral.sh`` or GitHub with ``--downloader_config``, or override
  Python interpreter archives in your root ``MODULE.bazel``:

  .. code-block:: output

     # .bazelrc
     common --downloader_config=%workspace%/bazel/downloader.cfg

     # bazel/downloader.cfg
     rewrite (releases\.astral\.sh)/(.*) https://<mirror>/astral/$2

  .. code-block:: bazel

     python = use_extension("@rules_python//python/extensions:python.bzl", "python")
     python.single_version_override(
         python_version = "3.14.10",
         sha256 = {"x86_64-unknown-linux-gnu": "<sha256>"},
         urls = ["https://<mirror>/cpython-3.14.10-x86_64.tar.zst"],
     )

* **Override a vendor SDK**: Replace ``pw_zephyr_config``
  (:cs:`zephyr/config/pw_zephyr_config.bzl`) in your root ``MODULE.bazel``:

  .. code-block:: bazel

     pw_zephyr_config = use_extension(
         "@pigweed//zephyr/config:pw_zephyr_config.bzl",
         "pw_zephyr_config",
     )
     override_repo(
         pw_zephyr_config,
         kconfig = "my_kconfig",
         zephyr = "my_zephyr",
         zephyr_version = "my_zephyr_version",
     )
