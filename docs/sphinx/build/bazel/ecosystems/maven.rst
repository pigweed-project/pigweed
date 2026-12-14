.. _docs-bazel-ecosystems-maven:

=================================
Java and Android packages (Maven)
=================================
Pigweed manages third-party Java and Android libraries (such as dependencies
for ``pw_rpc`` Java clients) with ``rules_jvm_external`` (``maven.install``)
behind ``@pigweed_maven_deps``. Downstream Bazel projects can mirror Maven
Central downloads or substitute their own pinned ``maven_install.json``
repository (for example, to select Android-specific artifact variants).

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

---------------------------------------
Adding, updating, and removing packages
---------------------------------------
#. Add, update, or remove coordinates (``group:artifact:version``) in
   ``maven.install`` inside :cs:`bazel/resolve.MODULE.bazel` (consumer) or
   :cs:`bazel/dev.MODULE.bazel` (test-only), and remove unused
   ``@pigweed_maven_deps//...`` references from ``BUILD.bazel``.
#. Regenerate ``maven_install.json`` with
   ``REPIN=1 bazelisk run @pigweed_maven_deps//:pin``.
#. Refresh ``MODULE.bazel.lock`` with
   ``bazelisk mod deps --lockfile_mode=update`` and test affected targets
   (``bazelisk test //pw_rpc/java/...``).

--------------------------------
Downstream overrides and mirrors
--------------------------------
* **Use a Maven mirror**: Rewrite ``repo1.maven.org`` URLs with
  ``--downloader_config`` in ``.bazelrc``:

  .. code-block:: output

     # .bazelrc
     common --downloader_config=%workspace%/bazel/downloader.cfg

     # bazel/downloader.cfg
     rewrite (repo1\.maven\.org/maven2)/(.*) https://<mirror>/maven2/$2

* **Override the Maven repository**: Replace ``pigweed_maven_deps`` in your
  root ``MODULE.bazel`` (for example, to select Guava's ``-android`` variant):

  .. code-block:: bazel

     maven = use_extension("@rules_jvm_external//:extensions.bzl", "maven")
     maven.install(
         name = "my_maven_deps",
         artifacts = [
             "com.google.guava:guava:31.0.1-android",
         ],
         lock_file = "//:maven_install.json",
     )
     use_repo(maven, "my_maven_deps")

     pw_maven_deps = use_extension(
         "@pigweed//pw_build:pw_maven_deps_extension.bzl",
         "pw_maven_deps_extension",
     )
     override_repo(
         pw_maven_deps,
         pigweed_maven_deps = "my_maven_deps",
     )
