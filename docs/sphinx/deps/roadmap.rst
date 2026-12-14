.. _docs-dependencies-roadmap:

================
Roadmap & status
================
This page captures Pigweed's dependency implementation status and roadmap
(current as of **December 1, 2026**) for its
:ref:`dependency architecture <docs-dependencies-architecture>`.

.. note::

   Full hermetic dependency management targets Bazel, Pigweed's primary build
   system. GN and CMake builds continue to use :ref:`module-pw_env_setup` and
   :ref:`module-pw_package`, while Android Soong (``Android.bp``) builds rely
   on project-managed source checkouts.

-----------------------
Current status and gaps
-----------------------
.. list-table::
   :header-rows: 1

   * - Area
     - Live today
     - Remaining gaps
   * - **Module layout**
     - Root :cs:`MODULE.bazel` includes :cs:`bazel/resolve.MODULE.bazel`
       (overrides) and :cs:`bazel/dev.MODULE.bazel` (dev dependencies such as
       ``sphinxdocs``, ``rules_doxygen``, ``rules_fuzzing``, and
       ``aspect_rules_js``). :cs:`pw_build/py/module_bazel_leak_test.py` and
       :cs:`pw_build/bazel_tests/non_root_test` enforce boundaries in CI;
       :cs:`pw_build/py/pw_build/bazel_to_gn.py` and :ref:`module-pw_fortifier`
       (dependency auditing) follow ``include()``.
     - ``rules_mypy`` stays in :cs:`MODULE.bazel` until the PyPI split.
       Root-only ``single_version_override`` patches do not propagate
       downstream, so consumers must copy them manually.
   * - **Bzlmod**
     - Consumer ``bazel_dep()`` dependencies resolve from :cs:`MODULE.bazel`.
     - Still resolves against the public Bazel Central Registry
       (``bcr.bazel.build``). Several upstream build rules and dev tools remain
       outside ``dev_dependency = True``.
   * - **Rust (crates.io)**
     - Overridable ``@rust_crates`` repository via
       :cs:`pw_build/pw_rust_crates_extension.bzl`, ``std`` / bare-metal
       ``no_std`` selection, ``override_repo``, SHA-256 ``Cargo.lock``, and CI
       ``cargo deny`` audits (see :ref:`module-pw_third_party_crates_io`).
     - Top-level :cs:`MODULE.bazel` calls ``crate.from_cargo`` outside dev
       scope, evaluating manifests even when overridden downstream.
   * - **Python (PyPI)**
     - Platform-specific SHA-256 lockfiles, ``PIGWEED_PIP_INDEX_URL`` mirror
       override, and offline source (``sdist``) builds (``--no-index
       --no-build-isolation``).
     - Top-level :cs:`MODULE.bazel` calls ``pip.parse`` outside dev scope,
       evaluating manifests even when overridden downstream.
   * - **CIPD**
     - Chromium's CIPD binary package service via ``cipd``,
       ``pw_cxx_toolchain``, and ``pw_rust`` (root tag overrides,
       ``override_repo``, and dev-only ``cipd_dev_ext`` repositories).
     - Pins still use mutable ``git_revision:`` and ``version:`` tags instead
       of SHA-256 instance IDs, and toolchain extensions still use legacy
       ``cipd_rules.bzl``.
   * - **Maven**
     - Compiles ``@pigweed_maven_deps``.
     - Evaluates unpinned in :cs:`MODULE.bazel` without an overridable module
       extension, and mixes test JARs with consumer JARs.
   * - **Go**
     - Resolves :cs:`go.mod` and :cs:`go.sum` through ``gazelle`` ``go_deps``.
     - Manifest files are not exported downstream, and dev tools remain in
       non-dev ``go_deps``.
   * - **JS / TS (pnpm)**
     - ``pw_web`` pins :cs:`pw_web/pnpm-lock.yaml` (SHA-512) and configures
       lifecycle-script allowlists (``allowBuilds``) and cooldown exclusions
       (``minimumReleaseAgeExclude``) in :cs:`pw_web/pnpm-workspace.yaml`.
     - Legacy ``package-lock.json`` files remain, presubmit still invokes
       ``npm install``, and ``pnpm`` auditing/cooldown enforcement is not yet
       wired up.
   * - **Platform extensions**
     - ``pw_zephyr_config`` (:cs:`zephyr/config/pw_zephyr_config.bzl`) exposes
       ``@kconfig``, ``@zephyr``, and ``@zephyr_version`` via ``override_repo``.
     - No tracked gaps.

-------
Roadmap
-------
Pigweed is completing the
:ref:`dependency architecture <docs-dependencies-architecture>` in two
milestones:

#. **Split MODULE.bazel into Core, Resolution, and Dev Module Files**: Move
   default extension repositories into :cs:`bazel/resolve.MODULE.bazel` and
   isolate upstream-only dependencies in :cs:`bazel/dev.MODULE.bazel`:

   * **Core and Resolution wiring**: Expose ``@rust_crates`` (via
     ``pw_rust_crates_extension`` with ``crates_std`` and ``crates_no_std``
     stub repositories), ``@pigweed_python_packages`` (via
     ``pw_py_packages_extension``), and ``@pigweed_maven_deps`` (via
     ``pw_maven_deps_extension``) in :cs:`MODULE.bazel`. Move default
     ``crate``, ``pip``, and ``maven`` calls to
     :cs:`bazel/resolve.MODULE.bazel` with ``dev_dependency = True`` and
     ``override_repo``.
   * **Lockfile exports and pip settings**: Export ``Cargo.toml`` and
     ``Cargo.lock`` from
     ``third_party/crates_io/crates_{std,no_std}/BUILD.bazel`` (matching
     :cs:`pw_env_setup/py/BUILD.bazel`). Move ``pip`` index config to
     ``pip.default(index_url = ...)`` with ``envsubst`` on ``pip.parse``.
   * **Bzlmod**: Keep consumer ``bazel_dep`` entries needed by public targets
     in :cs:`MODULE.bazel`. Wrap dev-only tools such as ``rules_probe_rs``,
     ``rules_libusb``, and ``picotool`` behind stub repositories (like
     ``@pw_docs_rules``) before moving them, and expand leak checks.
   * **crates.io**: Move upstream-only crates out of ``crates_std`` and
     ``crates_no_std`` into ``*_dev`` workspaces, and audit the transitive
     ``@crates`` repository.
   * **PyPI**: Split documentation, lint, and test packages out of the main
     lockfile into a dev lockfile.
   * **CIPD**: Update
     :cs:`pw_env_setup/bazel/cipd/private/versions/classify.bzl` for
     44-character base64url instance IDs and migrate ``pw_cxx_toolchain`` and
     ``pw_rust`` off ``cipd_rules.bzl``. Move the remaining dev tools
     (``qemu``, ``buildifier``, ``gn``) to ``cipd_dev_ext`` while keeping
     ``bloaty`` in ``cipd_ext``, and adopt SHA-256 pins with SLSA provenance
     and root-wins tags.
   * **Maven**: Pin ``maven_install.json`` with ``strict_visibility = True`` and
     declare ``error_prone_annotations``. Move test JARs to
     :cs:`bazel/dev.MODULE.bazel`, and expose ``@pigweed_maven_deps`` through
     ``pw_maven_deps_extension``.
   * **Go**: Export :cs:`go.mod` and :cs:`go.sum` from root :cs:`BUILD.bazel`
     and move dev-only Go tools to :cs:`bazel/dev.MODULE.bazel`.
   * **JS / TS**: Remove legacy ``package-lock.json`` files, migrate
     :cs:`pw_presubmit/py/pw_presubmit/npm_presubmit.py` off ``npm install``,
     set ``minimumReleaseAge``, and add ``pnpm`` parsing to
     :ref:`module-pw_fortifier`. Generate TS protobufs with Bazel's
     ``protoc``, bundle ``pw_console`` HTML scripts, and retire
     ``docker/Dockerfile.cache``.

#. **Launch the Pigweed Bazel Registry (PBR) and static archive mirror**:
   Publish Pigweed and vetted third-party modules to immutable static storage so
   builds stop depending on ``bcr.bazel.build``:

   * **PBR publishing**: Host reviewed overlays, nested workspace patches, and
     ``single_version_override`` patches in PBR ``source.json`` metadata,
     stripping root-only ``include()`` lines when publishing ``@pigweed``.
   * **SDK separation**: Move consumer hardware abstraction layers (HALs:
     ``stm32cube``, ``cmsis``, ``mcuxpresso``, ``smartfusion_mss``) to the PBR
     while keeping dev-only SDKs such as ``fuchsia_infra`` in
     :cs:`bazel/dev.MODULE.bazel`.
   * **Lockdown checks**: Point Pigweed's ``.bazelrc`` solely at the PBR,
     disable ``bcr.bazel.build``, and add ``--downloader_config`` host
     allowlists and lockfile checks in CI.
