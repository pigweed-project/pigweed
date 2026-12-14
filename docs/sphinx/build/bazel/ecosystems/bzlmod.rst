.. _docs-bazel-ecosystems-bzlmod:

=======================================
Bzlmod and Pigweed Bazel Registry (PBR)
=======================================
Pigweed manages its Bazel rulesets, C/C++ libraries, and module graph with
Bzlmod and the :ref:`Pigweed Bazel Registry (PBR) <docs-glossary-pbr>`.
Rather than pulling modules directly from the public Bazel Central Registry
(BCR), Pigweed publishes vetted module versions, missing ``BUILD.bazel``
overlays, reviewed shared patches, and SHA-256-verified archive mirrors in the
PBR so downstream builds stay reproducible and auditable without forking
upstream modules.

This guide is part of Pigweed's :ref:`docs-dependencies-architecture` (see
:ref:`docs-dependencies` for the rationale behind a curated registry,
:ref:`docs-bazel-ecosystems` for other package sources, and
:ref:`docs-bazel-dependencies` for Bzlmod basics).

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
#. Declare, update, or remove consumer dependencies in :cs:`MODULE.bazel` (and
   update ``_ALLOWED_NON_DEV_BAZEL_DEPS`` in
   :cs:`pw_build/py/module_bazel_leak_test.py`), or contributor tools in
   :cs:`bazel/dev.MODULE.bazel` with ``dev_dependency = True``. Clean up unused
   ``BUILD.bazel`` references on removal.
#. Refresh ``MODULE.bazel.lock`` and nested workspace lockfiles (see
   :ref:`docs-bazel-lockfile`) and verify lockfile checks:

   .. code-block:: console

      $ bazelisk mod deps --lockfile_mode=update
      $ pw presubmit --step lockfile_check

--------------------------------
Downstream overrides and mirrors
--------------------------------
* **Use a local or mirrored registry**: Point ``.bazelrc`` at a local PBR
  checkout (for cold zero-network builds, see
  :ref:`docs-dependencies-architecture`):

  .. code-block:: output

     # .bazelrc
     common --registry=file://%workspace%/third_party/pigweed_registry

* **Override module versions locally**: Use ``single_version_override``,
  ``archive_override``, or ``local_path_override`` in your root
  ``MODULE.bazel`` (avoid ``git_override`` in offline builds).
* **Override optional extension repositories**: Add the real module to your
  root ``MODULE.bazel`` and redirect Pigweed's stub repository with
  ``override_repo`` (for example, see
  :ref:`module-pw_fuzzer-guides-using_libfuzzer` to override
  ``@pw_fuzzing_rules`` with ``rules_fuzzing`` for fuzz tests).
