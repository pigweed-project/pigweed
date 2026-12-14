.. _docs-bazel-ecosystems-go:

===================
Go modules (go.mod)
===================
Pigweed manages third-party Go modules with Gazelle's ``go_deps`` extension and
``rules_go`` (``@io_bazel_rules_go``). Downstream Bazel projects that build Go
targets can redirect fetches through an internal ``GOPROXY`` or override module
versions from their root ``go.mod``.

This guide is part of Pigweed's :ref:`docs-dependencies-architecture` (see
:ref:`docs-bazel-ecosystems` for other package sources, :ref:`docs-pw-style-go`
for Go coding conventions, and :ref:`docs-bazel-ecosystems-runtimes-sdks` for
Go SDK toolchains).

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

--------------------------------------
Adding, updating, and removing modules
--------------------------------------
#. Update :cs:`go.mod` and :cs:`go.sum` with ``go get <module>@<version>`` and
   ``go mod tidy``.
#. Expose consumer repositories with ``use_repo(go_deps, ...)`` in
   :cs:`MODULE.bazel` (or import contributor tools with ``dev_dependency =
   True`` in :cs:`bazel/dev.MODULE.bazel`).
#. Refresh ``MODULE.bazel.lock`` with
   ``bazelisk mod deps --lockfile_mode=update`` and test affected Go targets.

--------------------------------
Downstream overrides and mirrors
--------------------------------
* **Use a Go proxy or offline cache**: Set ``--repo_env=GOPROXY=...`` in
  ``.bazelrc`` to an internal proxy URL, a local ``file:///path/to/proxy``
  cache, or ``off`` when vendoring:

  .. code-block:: output

     # .bazelrc
     common --repo_env=GOPROXY=https://<mirror>

* **Override Go module versions or apply patches**: Pass your root ``go.mod``
  to ``go_deps.from_file`` in ``MODULE.bazel`` to pick newer versions, or use
  ``go_deps.archive_override`` / ``go_deps.module_override`` for custom mirrors
  and patches:

  .. code-block:: bazel

     go_deps = use_extension("@bazel_gazelle//:extensions.bzl", "go_deps")
     go_deps.from_file(go_mod = "//:go.mod")
