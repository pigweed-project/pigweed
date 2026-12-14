.. _docs-bazel-ecosystems:

================================
External packages and toolchains
================================
Pigweed integrates external dependencies across nine package and toolchain
sources. Each guide below covers :ref:`supported capabilities
<docs-bazel-ecosystems-rubric>`, contributor workflows, and downstream
overrides.

.. note::

   These pages describe Pigweed's target dependency architecture; see
   :ref:`docs-dependencies-roadmap` for rollout status at ``HEAD``.

---------------------------
Layer 1: Bazel module graph
---------------------------
.. grid:: 1

   .. grid-item-card:: :octicon:`package` Bzlmod and Pigweed Bazel Registry (PBR)
      :link: docs-bazel-ecosystems-bzlmod
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      Declaring Bazel modules in ``MODULE.bazel``, updating
      ``MODULE.bazel.lock``, and configuring ``--registry`` or module
      overrides.

----------------------------------
Layer 2: Language package managers
----------------------------------
.. grid:: 2

   .. grid-item-card:: :octicon:`package` Rust crates (crates.io)
      :link: docs-bazel-ecosystems-rust
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      ``@rust_crates`` platform selection, ``Cargo.lock`` + ``cargo deny``
      audits, and downstream ``override_repo`` support.

   .. grid-item-card:: :octicon:`package` Python packages (PyPI)
      :link: docs-bazel-ecosystems-python
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      ``rules_python`` SHA-256 lockfiles, offline source builds,
      ``PIGWEED_PIP_INDEX_URL`` mirrors, and ``override_repo``.

.. grid:: 2

   .. grid-item-card:: :octicon:`package` Go modules (go.mod)
      :link: docs-bazel-ecosystems-go
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      Gazelle ``go_deps`` resolution, SHA-256 ``go.sum`` checksums, and
      ``GOPROXY`` redirection.

   .. grid-item-card:: :octicon:`package` Java and Android packages (Maven)
      :link: docs-bazel-ecosystems-maven
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      ``rules_jvm_external`` pinning via ``maven_install.json``, strict
      visibility, and Android artifact overrides.

.. grid:: 1

   .. grid-item-card:: :octicon:`package` JavaScript and TypeScript (pnpm)
      :link: docs-bazel-ecosystems-pnpm
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      ``aspect_rules_js`` tooling, SHA-512 lockfiles, lifecycle allowlists, and
      registry mirrors.

-------------------------------------------------
Layer 3: Binaries, toolchains, runtimes, and SDKs
-------------------------------------------------
.. grid:: 2

   .. grid-item-card:: :octicon:`package` Prebuilt binaries (CIPD)
      :link: docs-bazel-ecosystems-cipd
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      SHA-256 instance pins with SLSA provenance, ``CIPD_CACHE_DIR``, and
      local ``override_repo`` setups.

   .. grid-item-card:: :octicon:`tools` Compiler toolchains (C/C++ and Rust)
      :link: docs-bazel-ecosystems-toolchains
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      ``pw_cxx_toolchain`` and ``pw_rust`` version pins, custom
      ``cc_toolchain`` registration, and local overrides.

.. grid:: 1

   .. grid-item-card:: :octicon:`cpu` Prebuilt runtimes and vendor SDKs
      :link: docs-bazel-ecosystems-runtimes-sdks
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      Rule-managed interpreters, PBR HAL overlays, ``pw_zephyr_config``, and
      download rewrites.

.. _docs-bazel-ecosystems-rubric:

--------------------------------
Supported capability definitions
--------------------------------
Each guide lists whether its package or toolchain source supports
(:bdg-success:`Yes` or :bdg-danger:`No`) each of the following capabilities:

.. list-table::
   :header-rows: 1

   * - Capability
     - Definition
   * - **Cryptographic checksums**
     - Artifacts verified by immutable SHA-256 / SHA-512 hash.
   * - **Transitive dependency inventory**
     - Full direct and transitive dependency graph exported in machine-readable
       lockfiles. These lockfiles provide the version and hash inputs needed
       to generate `SPDX <https://spdx.dev/>`__ or `CycloneDX
       <https://cyclonedx.org/>`__ Software Bills of Materials (SBOMs).
   * - **Local mirror**
     - Internet downloads disabled and replaced with a local mirror.
   * - **Offline builds**
     - Can build completely offline from locally checked-in or vendored files.
   * - **Bring your own versions**
     - Downstream projects can substitute their own versions, lockfiles, or
       toolchains.

.. toctree::
   :maxdepth: 1
   :hidden:

   bzlmod
   rust
   python
   go
   maven
   pnpm
   cipd
   toolchains
   runtimes_and_sdks
