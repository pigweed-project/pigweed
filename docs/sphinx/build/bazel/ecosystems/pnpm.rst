.. _docs-bazel-ecosystems-pnpm:

================================
JavaScript and TypeScript (pnpm)
================================
Pigweed manages JavaScript and TypeScript packages for its web tooling (such as
``pw_web``) with ``aspect_rules_js`` and ``pnpm`` behind ``@npm``. All Node
modules and extensions live in Pigweed's Dev Module File, so downstream
projects that depend on ``@pigweed`` never fetch these packages.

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
#. Edit dependencies in :cs:`package.json`, :cs:`pw_web/package.json`, or
   :cs:`pw_async2/codelab/webui/package.json` (plus ``allowBuilds``,
   security ``overrides``, or ``minimumReleaseAge`` in
   :cs:`pw_web/pnpm-workspace.yaml`), and remove unused ``@npm//...``
   references.
#. Regenerate :cs:`pw_web/pnpm-lock.yaml` with
   ``npm --prefix pw_web run generate-pnpm-lockfile``.
#. Refresh ``MODULE.bazel.lock`` with
   ``bazelisk mod deps --lockfile_mode=update`` and test affected targets
   (``bazelisk test //pw_web/...``).

--------------------------------
Downstream overrides and mirrors
--------------------------------
When building Pigweed directly, redirect npm downloads with
``--downloader_config`` or configure ``npm.npm_translate_lock`` with an
internal ``.npmrc``:

.. code-block:: output

   # .bazelrc
   common --downloader_config=%workspace%/bazel/downloader.cfg

   # bazel/downloader.cfg
   rewrite (registry\.npmjs\.org)/(.*) https://<mirror>/npm/$2
