.. _docs-dependencies-roadmap:

================
Roadmap & status
================
This page captures Pigweed's dependency implementation status and roadmap
(current as of **December 1, 2026**) for its
:ref:`dependency architecture <docs-build-dependency-architecture>`.

.. note::

   Full hermetic dependency management targets Bazel, Pigweed's primary build
   system. GN and CMake builds continue to use :ref:`module-pw_env_setup` and
   :ref:`module-pw_package`, while Android Soong (``Android.bp``) builds rely
   on project-managed source checkouts.

--------------
Current status
--------------
Several core components of the architecture are already in production in
Pigweed:

* **Rust (crates.io)**: ``@rust_crates`` indirection via
  :cs:`pw_build/pw_rust_crates_extension.bzl` with ``std`` / ``no_std`` platform
  constraint selection, ``override_repo`` support, SHA-256 ``Cargo.lock``
  checksums, and ``cargo deny`` license and advisory checks in CI (see
  :ref:`module-pw_third_party_crates_io`).
* **Python (PyPI)**: Platform-specific, SHA-256 hash-pinned lockfiles,
  configurable ``PIGWEED_PIP_INDEX_URL`` index redirection, and hermetic local
  ``sdist`` builds using ``--no-index`` and ``--no-build-isolation``.
* **Prebuilt binaries and toolchains (CIPD)**: ``cipd``, ``pw_cxx_toolchain``,
  and ``pw_rust`` extensions supporting root-module toolchain tag overrides,
  ``dev_dependency = True`` toolchain registrations, ``override_repo`` escape
  hatches, and **7** dev-only ``cipd_dev_ext`` repositories.
* **Bzlmod hygiene**: ``dev_dependency = True`` module declarations
  (``rules_doxygen``, ``rules_mypy``, ``sphinxdocs``, ``fuzztest``,
  ``rules_fuzzing``, ``flatbuffers``, ``aspect_bazel_lib``,
  ``aspect_rules_esbuild``, ``aspect_rules_js``, ``rules_nodejs``) and
  non-root consumer CI testing (:cs:`pw_build/bazel_tests/non_root_test`).
* **Module file layout**: Root :cs:`MODULE.bazel` split via ``include()``
  into the Resolution Module File (:cs:`bazel/resolve.MODULE.bazel`, every
  module override) and Dev Module File (:cs:`bazel/dev.MODULE.bazel`, every
  ``dev_dependency = True`` declaration except ``rules_mypy`` and its ``types``
  extension, which stay in the root file until the PyPI split), enforced by
  :cs:`pw_build/py/module_bazel_leak_test.py`. :ref:`module-pw_fortifier`
  scanners and :cs:`pw_build/py/pw_build/bazel_to_gn.py` follow ``include()``
  into both files.
* **Go and JavaScript workspaces**: Go dependencies resolve through
  :cs:`go.mod` and :cs:`go.sum` using ``gazelle`` ``go_deps``. ``pw_web``
  pins packages in :cs:`pw_web/pnpm-lock.yaml` (with SHA-512 hashes), and
  :cs:`pw_web/pnpm-workspace.yaml` configures ``allowBuilds`` and
  ``minimumReleaseAgeExclude``.
* **Configurable platform hooks**: ``pw_zephyr_config``
  (:cs:`zephyr/config/pw_zephyr_config.bzl`) already uses this
  ``override_repo`` pattern in production to expose ``@kconfig``,
  ``@zephyr``, and ``@zephyr_version``.

-------------------
Current limitations
-------------------
* **Unconditional crate.from_cargo and pip.parse evaluation**: Pigweed's
  top-level :cs:`MODULE.bazel` still invokes ``crate`` (``crate.from_cargo``
  for ``crates_std`` and ``crates_no_std``) and ``pip`` (``pip.parse`` for
  ``pigweed_python_packages``) in its non-dev module configuration. If a
  downstream or offline project uses ``@rules_rust``'s ``crate`` or
  ``@rules_python``'s ``pip`` extension, Bazel evaluates Pigweed's default
  manifests even when the resulting hub repository is overridden.
* **Non-propagating module patches**: Required portability and security patches
  in :cs:`bazel/resolve.MODULE.bazel` currently rely on root-only
  ``single_version_override`` declarations, which Bazel ignores when
  ``@pigweed`` is consumed as a dependency. Downstream roots must duplicate
  those patches manually.
* **Direct BCR resolution and remaining dev-dependency bloat**: Pigweed still
  resolves Bazel modules directly against ``bcr.bazel.build``, and a number of
  upstream-only build rules, Python packages, crates, and CIPD tools have not
  yet been isolated behind ``dev_dependency = True``.
* **Unpinned Maven dependencies**: ``@pigweed_maven_deps`` still evaluates in
  the Core Module File without a pinned ``maven_install.json`` lockfile or
  wrapper extension. Test JARs are mixed with consumer JARs, and
  ``pw_rpc/java`` relies on an undeclared ``error_prone_annotations``
  dependency.
* **JS/TS lockfile gaps**: Duplicate ``package-lock.json`` files remain
  alongside ``pnpm-lock.yaml``,
  :cs:`pw_presubmit/py/pw_presubmit/npm_presubmit.py` still runs
  ``npm install``, :ref:`module-pw_fortifier` does not yet parse
  ``pnpm-lock.yaml``, and ``minimumReleaseAge`` is not configured alongside
  ``minimumReleaseAgeExclude``.
* **Go manifest exports and duplicate toolchains**: Root :cs:`BUILD.bazel`
  does not yet export :cs:`go.mod` and :cs:`go.sum`, dev-only Go tools are
  still declared in the non-dev ``go_deps`` configuration, and CIPD's
  ``pigweed.go`` (``gofmt``) duplicates ``go_sdk``.
* **Mutable CIPD tags and version checks**: CIPD pins still use mutable tags
  (``git_revision:`` and ``version:``) instead of SHA-256 instance IDs.
  :cs:`pw_env_setup/bazel/cipd/private/versions/classify.bzl` checks for
  64-character hex instead of CIPD's 44-character base64url instance IDs
  (and treats key-value tags as immutable), while ``pw_cxx_toolchain`` and
  ``pw_rust`` still use ``cipd_rules.bzl``.

-------
Roadmap
-------
Pigweed is completing the
:ref:`dependency architecture <docs-build-dependency-architecture>` in two
milestones:

#. **Split MODULE.bazel into Core, Resolution, and Dev Module Files and prune
   dev dependencies**: The three-file layout and its tooling checks are in place
   (see `Current status`_); next is moving the bindings into those files. Expose
   ``@rust_crates`` (via ``pw_rust_crates`` with ``crates_std`` and
   ``crates_no_std`` stubs), ``@pigweed_python_packages`` (via
   ``pw_py_packages``), and ``@pigweed_maven_deps`` (via ``pw_maven_deps``) in
   the Core Module File. Move Pigweed's default ``crate``, ``pip``, and
   ``maven`` extensions into :cs:`bazel/resolve.MODULE.bazel` as
   ``dev_dependency = True`` usages wired with ``override_repo``. That way,
   downstream projects avoid evaluating Pigweed's manifests and can run those
   package managers independently or substitute their own hubs. Also export
   ``Cargo.toml`` and ``Cargo.lock`` from
   ``third_party/crates_io/crates_{std,no_std}/BUILD.bazel`` (matching
   :cs:`pw_env_setup/py/BUILD.bazel`), move ``pip`` index configuration to
   ``pip.default(index_url = ...)`` with ``envsubst`` on ``pip.parse``, and
   isolate upstream-only dependencies in ``bazel/dev.MODULE.bazel``:

   * **Bzlmod**: Each of the **27** non-dev ``bazel_dep`` entries left in the
     Core Module File (**38** total) is used by targets that downstream
     projects can build today, so none can move to the Dev Module File as-is.
     Moving more (such as ``rules_probe_rs``, ``rules_libusb``, and
     ``picotool``, which the RP2 flashing and test tools use) first needs a
     stub repository that downstream projects bind with ``override_repo``,
     like ``@pw_docs_rules`` and ``@pw_fuzzing_rules``. Also expand non-root
     CI leak checks.
   * **crates.io**: Split upstream-only test, CLI, and board-example crates out
     of ``crates_std`` (**32** crates) and ``crates_no_std`` (**13** crates)
     into ``crates_std_dev`` and ``crates_no_std_dev``, and audit the
     transitive ``@crates`` hub (**18** crates).
   * **PyPI**: Split documentation, lint, and test packages out of the
     **130**-package main lockfile into a dev lockfile.
   * **CIPD**: Update
     :cs:`pw_env_setup/bazel/cipd/private/versions/classify.bzl` for
     44-character base64url instance IDs, migrate ``pw_cxx_toolchain`` and
     ``pw_rust`` off ``cipd_rules.bzl``, and move the **4** remaining dev-only
     tools (``qemu``, ``buildifier``, ``gn``, ``go``) to ``cipd_dev_ext`` while
     updating ``pw_presubmit/py`` defaults and ``pw_kernel/examples/adventure``.
     (``bloaty`` stays in ``cipd_ext`` for :cs:`pw_bloat/py/BUILD.bazel`.)
     Standardize SHA-256 instance IDs with SLSA provenance and align root-wins
     tag precedence.
   * **Maven**: Pin ``maven_install.json`` with ``strict_visibility = True``,
     declare ``error_prone_annotations``, move test JARs to the Dev Module File,
     and bind ``@pigweed_maven_deps`` through ``pw_maven_deps``.
   * **Go**: Export :cs:`go.mod` and :cs:`go.sum` from root :cs:`BUILD.bazel`,
     move dev-only Go tools to the Dev Module File, and standardize on
     ``go_sdk``.
   * **JS / TS**: Remove legacy ``package-lock.json`` files, set
     ``minimumReleaseAge``, add ``pnpm`` support to :ref:`module-pw_fortifier`,
     generate TS protobufs with Bazel's ``protoc``, pin or bundle
     ``pw_console`` HTML scripts, and retire ``docker/Dockerfile.cache``.

#. **Launch the Pigweed Bazel Registry and static archive mirror**: Set up the
   Git-reviewed PBR repository and CI publishing pipeline to immutable static
   storage (stripping root-only ``include()`` lines when publishing ``@pigweed``
   itself). Move ``single_version_override`` patches, ``BUILD.bazel`` overlays,
   nested workspace patches, and consumer SDKs (``stm32cube``, ``cmsis``,
   ``mcuxpresso``, ``smartfusion_mss``) into PBR ``source.json`` metadata,
   keeping dev-only SDKs like ``fuchsia_infra`` in the Dev Module File. Then
   switch Pigweed's ``.bazelrc`` to resolve exclusively from PBR with
   ``bcr.bazel.build`` disabled, and add ``--downloader_config`` host
   allowlists and static lockfile checks in CI.
