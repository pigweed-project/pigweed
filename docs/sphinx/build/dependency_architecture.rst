.. _docs-build-dependency-architecture:

=======================
Dependency architecture
=======================
This document describes Pigweed's architecture for managing external
dependencies in Bazel across **Bzlmod**, **crates.io**, **PyPI**, **CIPD**,
**Go**, **Maven**, **pnpm**, and prebuilt SDKs, covering the build mechanisms
and operational workflows for upstream Pigweed developers, downstream product
developers, and downstream platform builders.

.. note::

   This architecture is actively rolling out: components are written in the
   present tense to describe Pigweed's end state rather than what is
   implemented at ``HEAD`` today. See :ref:`docs-dependencies-roadmap` for
   current status. For the underlying motivation and design principles, see
   :ref:`docs-dependencies`. For introductory Bzlmod concepts, see
   :ref:`docs-bazel-dependencies`.

---------------------
Architecture overview
---------------------
Pigweed's Bazel configuration has to support two distinct workflows from one
repository. Contributors working inside Pigweed itself expect tests, linters,
documentation builders, and working lockfiles out of the box. Downstream product
developers and platform builders, by contrast, consume Pigweed as an external
dependency and need full authority over resolved versions, internal mirrors, and
toolchains without forking Pigweed's build files.

To serve both groups together, Pigweed builds its Bazel dependency architecture
around three ideas:

* **A curated Bazel registry (Pigweed Bazel Registry, PBR)**: Instead of
  pulling Bazel modules directly from the public Bazel Central Registry
  (``bcr.bazel.build``), builds resolve modules through a curated Pigweed
  registry hosting vetted versions, SHA-256-verified source archives, and shared
  patches.
* **Three role-based module files**: Rather than combining every dependency into
  one monolithic ``MODULE.bazel`` file, Pigweed separates its definitions into
  three named files joined unconditionally at Pigweed's root via Bazel's
  ``include()`` directive (which release packaging strips when publishing to
  PBR): the **Core Module File** (downstream consumer requirements), the
  **Resolution Module File** (Pigweed's default Cargo, ``pip``, and Maven
  lockfile bindings plus root-only overrides), and the **Dev Module File**
  (upstream-only lint, docs, and test tools). Downstream builds using PBR
  evaluate only the Core Module File (and non-registry overrides ignore the
  ``dev_dependency = True`` tags and overrides in the other two files), while
  Pigweed contributors evaluate all three.
* **Overridable language and toolchain repositories**: Pigweed build definitions
  reference shared logical repository names rather than hardcoding upstream
  lockfiles or URLs. Downstream roots can supply Pigweed's exported lockfiles,
  redirect Python fetches in ``.bazelrc``, or swap in their own repositories
  with ``override_repo`` (or register custom toolchains).

.. mermaid::

   flowchart TD
       Up["Upstream Pigweed Root"]
       Down["Downstream Root<br/>(Platform or Product)"]

       subgraph PW["@pigweed"]
           direction LR
           Dev["Dev Module File<br/>bazel/dev.MODULE.bazel<br/>Upstream-only tools &amp; pnpm"]
           Res["Resolution Module File<br/>bazel/resolve.MODULE.bazel<br/>Default Cargo, pip, and Maven bindings"]
           Mod["Core Module File<br/>MODULE.bazel<br/>Consumer bazel_dep &amp; extensions"]
       end

       subgraph Eco["External Package Sources"]
           direction LR
           Bzl["Bzlmod &amp; SDKs<br/>Pigweed Bazel Registry (PBR),<br/>pw_zephyr_config, --registry"]
           Crates["crates.io (@rust_crates)<br/>pw_rust_crates +<br/>override_repo"]
           PyPI["PyPI (@pigweed_python_packages)<br/>PIGWEED_PIP_INDEX_URL or<br/>pw_py_packages + override_repo"]
           Lang["Go &amp; Maven<br/>go.sum, pw_maven_deps,<br/>maven_install.json"]
           CIPD["CIPD &amp; rule runtimes<br/>SHA-256 packages, custom<br/>toolchains, override_repo"]
       end

       Up -->|"activates"| Dev
       Up -->|"activates"| Res
       Up -->|"root module"| Mod
       Down -->|"bazel_dep(name = 'pigweed')<br/>ignores Dev & Resolution"| Mod
       Mod --> Bzl
       Mod --> Crates
       Mod --> PyPI
       Mod --> Lang
       Mod --> CIPD

----------------------
Ecosystem architecture
----------------------
Bazel modules (Bzlmod) and Pigweed Bazel Registry
=================================================
Pigweed Bazel Registry (PBR) and archive mirror
-----------------------------------------------
Pigweed continues to upstream module definitions and fixes to the public Bazel
Central Registry (BCR) where feasible. Even with active BCR upstreaming,
resolving directly from ``bcr.bazel.build`` leaves gaps for embedded firmware
projects, so Pigweed builds resolve exclusively from the **Pigweed Bazel
Registry (PBR)**:

* **Propagated patches and embedded-only packages**: Bazel ignores
  ``single_version_override`` in non-root modules. Hosting in-flight fixes,
  embedded workarounds, and ``BUILD.bazel`` / ``MODULE.bazel`` overlays for
  non-BCR vendor SDKs and C/C++ libraries directly in PBR ``source.json``
  metadata lets every downstream consumer inherit them automatically while
  upstream changes are reviewed—or where upstream BCR lacks a maintainer.
* **Single static mirror instead of scattered release URLs**: Public BCR holds
  metadata while pointing across dozens of external download hosts. PBR pairs
  Git-reviewed metadata with deterministically packaged tarballs on one
  immutable static mirror, verified by SHA-256 ``integrity`` hashes—shrinking
  network allowlists, surviving upstream outages, and simplifying offline
  mirrors.
* **Vetted boundary, retention, and quarantine**: Disabling ``bcr.bazel.build``
  (for example, ``common --registry=https://<mirror>/pigweed-registry`` in
  ``.bazelrc``) prevents silent fallback to unvetted transitive modules or
  versions while still running Minimum Version Selection (MVS) across the
  curated graph. Published
  versions stay available for fixed release branches and are removed only for
  emergency security revocations. Paired with
  ``common --incompatible_autoload_externally=`` (disabling legacy implicit rule
  loading, default in Bazel 9), Bazel downloads zero archives for unused rule
  sets or unselected versions.

Modular MODULE.bazel structure
------------------------------
Pigweed organizes its root :cs:`MODULE.bazel` into three named files using
Bazel's ``include()`` directive. Upstream-only tooling and default lockfile
bindings are isolated using ``dev_dependency = True`` on ``bazel_dep``,
``use_extension``, and ``register_toolchains`` declarations (plus root-only
overrides), giving each file a clear role:

* **Core Module File** (:cs:`MODULE.bazel`): Declares ``module(name =
  "pigweed")``, minimum compatible consumer ``bazel_dep()`` versions, Pigweed's
  wrapper and toolchain extensions (``pw_rust_crates``, ``pw_py_packages``,
  ``pw_maven_deps``, ``pw_cxx_toolchain``, ``pw_rust``, and ``cipd``),
  ``use_repo(...)`` bindings, and ``include()`` calls to the Resolution Module
  File and Dev Module File. Every downstream project evaluates this file.
* **Resolution Module File** (``bazel/resolve.MODULE.bazel``): Holds Pigweed's
  root-only module overrides along with ``crate`` (``crate.from_cargo``),
  ``pip`` (``pip.default`` / ``pip.parse``), and ``maven`` (``maven.install``)
  initialized via ``use_extension(..., dev_dependency = True)``. Because
  ``include()`` files are lexically scoped, it binds its own
  ``dev_dependency = True`` handles to ``pw_rust_crates``, ``pw_py_packages``,
  and ``pw_maven_deps`` and connects Pigweed's resolved hubs via
  ``override_repo``. Bazel skips ``dev_dependency = True`` extension usages and
  ignores overrides when Pigweed is consumed as ``@pigweed``, so downstream
  builds never evaluate Pigweed's Cargo, ``pip``, or Maven manifests or hit
  extension hub conflicts. Downstream projects cannot ``include()`` this file
  directly; to reuse Pigweed's Rust, Python, or Maven pins, pass
  ``@pigweed//...`` lockfile targets to ``crate.from_cargo``, ``pip.parse``,
  or ``maven.install`` in your own ``MODULE.bazel``.
* **Dev Module File** (``bazel/dev.MODULE.bazel``): Holds
  ``bazel_dep(..., dev_dependency = True)``,
  ``use_extension(..., dev_dependency = True)``, and dev-only toolchains
  required solely to develop, lint, test, and document Pigweed itself (such as
  Doxygen, ``mypy``, Sphinx, fuzzers, and board test runners). Downstream
  builds ignore these declarations (and registry packages omit the
  ``include()``).

.. code-block:: bazel

   # Core Module File (MODULE.bazel: works both at Pigweed's root and as @pigweed)
   module(name = "pigweed")

   bazel_dep(name = "bazel_skylib", version = "1.9.0")
   bazel_dep(name = "platforms", version = "1.1.0")
   bazel_dep(name = "rules_cc", version = "0.2.22")

   include("//bazel:resolve.MODULE.bazel")
   include("//bazel:dev.MODULE.bazel")

Because Bazel skips ``dev_dependency = True`` usages and ignores overrides in
non-root modules, ``bazelisk build //...`` works out of the box at Pigweed's
root while downstream roots keep full authority over dependency resolution. Note
that Bazel permits ``include()`` only in the root module or modules under a
non-registry override (such as ``git_override``, ``archive_override``, or
``local_path_override``), so publishing ``@pigweed`` itself as a module in PBR
requires stripping the two ``include()`` lines during registry packaging.

:cs:`pw_build/py/module_bazel_leak_test.py` enforces these per-file rules,
rejecting unallowlisted non-dev declarations and overrides in the Core Module
File and module overrides outside the Resolution Module File.

A ``load()`` from a ``dev_dependency = True`` module fails when Pigweed is
consumed as ``@pigweed``. Because nearly every module's ``BUILD.bazel`` loads
``sphinx_docs_library``, those files load it from ``@pw_docs_rules``
(:cs:`pw_build/pw_docs_rules_extension.bzl`) instead:

* **Downstream**, ``@pw_docs_rules`` is a stub whose ``sphinx_docs_library``
  wraps ``filegroup``, keeping ``sphinxdocs`` out of the downstream module
  graph.
* **Upstream**, the Dev Module File declares ``sphinxdocs`` with
  ``dev_dependency = True`` and binds it over ``@pw_docs_rules`` via
  ``override_repo`` to build pigweed.dev.

A downstream root that builds its own Sphinx site from Pigweed's
``sphinx_docs_library`` targets can bind its own ``sphinxdocs`` the same way:

.. code-block:: bazel

   bazel_dep(name = "sphinxdocs", version = "2.2.0")

   pw_docs_rules = use_extension(
       "@pigweed//pw_build:pw_docs_rules_extension.bzl",
       "pw_docs_rules",
   )
   override_repo(pw_docs_rules, pw_docs_rules = "sphinxdocs")

Fuzzing follows the same pattern. ``BUILD.bazel`` files load ``cc_fuzz_test``
from the ``@pw_fuzzing_rules`` stub
(:cs:`pw_fuzzer/pw_fuzzing_rules_extension.bzl`), and no ``BUILD.bazel`` file
names ``fuzztest``. This keeps ``rules_fuzzing``, ``fuzztest``, and their
dependencies out of the module graph of a project that does not fuzz. See
:ref:`module-pw_fuzzer-guides-using_libfuzzer` for binding ``rules_fuzzing``.

The JavaScript rules have no stub. Pigweed's TypeScript packages (such as
:cs:`pw_web` and :cs:`pw_rpc/ts`) only build when Pigweed is the root module;
other packages load ``copy_to_bin`` from :cs:`pw_build/copy_to_bin.bzl` so they
remain loadable downstream.

Rust crates (crates.io)
=======================
Pigweed manages third-party crates using
``@rules_rust//crate_universe:extensions.bzl`` (``crate.from_cargo``) and
separates consumer crates from upstream-only development crates:

* **Consumer crates (@rust_crates)**: Public host ``std`` and embedded
  ``no_std`` Rust targets depend on ``@rust_crates``, an alias repository
  generated by ``pw_rust_crates_extension``
  (:cs:`pw_build/pw_rust_crates_extension.bzl`; see
  :ref:`module-pw_third_party_crates_io`) that uses platform constraints to
  select between ``crates_std`` and ``crates_no_std``. Because ``rules_rust``
  rejects non-dev ``crate`` usages without ``.from_cargo`` tags, Pigweed keeps
  ``crate`` out of the Core Module File; instead, ``pw_rust_crates_extension``
  exposes stub ``crates_std`` and ``crates_no_std`` repositories that Pigweed's
  Resolution Module File wires up via ``override_repo``. Non-Rust downstream
  projects never trigger Cargo evaluation.
* **Upstream dev-only crates (@rust_dev_crates)**: Crates used only by Pigweed's
  own CLI tools, unit tests, and board examples live in ``crates_std_dev`` and
  ``crates_no_std_dev`` inside the Dev Module File
  (``bazel/dev.MODULE.bazel``), keeping downstream crate manifests minimal.

Crate updates are gated by ``Cargo.lock`` SHA-256 checksums and ``cargo deny``
license and security advisory checks. Downstream Rust consumers wire crates into
Pigweed uniformly with ``override_repo(pw_rust_crates, ...)``—either overriding
``crates_std`` and ``crates_no_std`` to preserve Pigweed's ``std`` / ``no_std``
feature splitting (against Pigweed's exported lockfiles or the product's own
manifests), or overriding ``rust_crates`` wholesale with a single unified or
vendored repository:

.. code-block:: bazel

   crate = use_extension("@rules_rust//crate_universe:extensions.bzl", "crate")
   crate.from_cargo(
       name = "my_crates_std",
       cargo_lockfile = "//:Cargo.std.lock",
       manifests = ["//:Cargo.std.toml"],
   )
   crate.from_cargo(
       name = "my_crates_no_std",
       cargo_lockfile = "//:Cargo.no_std.lock",
       manifests = ["//:Cargo.no_std.toml"],
   )
   use_repo(crate, "my_crates_no_std", "my_crates_std")

   pw_rust_crates = use_extension(
       "@pigweed//pw_build:pw_rust_crates_extension.bzl",
       "pw_rust_crates_extension",
   )
   override_repo(
       pw_rust_crates,
       crates_std = "my_crates_std",
       crates_no_std = "my_crates_no_std",
   )
   # Or replace @rust_crates directly with a single custom repository:
   # override_repo(pw_rust_crates, rust_crates = "local_rust_crates")

Downstream projects that use additional Cargo workspaces can follow this same
wrapper extension and ``override_repo`` pattern for each one.

Python packages (PyPI)
======================
Pigweed resolves Python packages through ``rules_python``'s ``pip`` extension
(``pip.default`` and ``pip.parse``) from platform-specific, SHA-256 hash-pinned
lockfiles. Packages resolve to prebuilt binary wheels (``.whl``) wherever
available; ``sdist``-only packages are built locally with ``--no-index`` and
``--no-build-isolation`` against ``rules_python``'s hermetic ``setuptools`` and
``wheel`` packages so ``pip`` never makes unverified network calls:

* **Configurable package index**: Builds default to ``https://pypi.org/simple``
  via ``pip.default(index_url = ...)`` paired with
  ``envsubst = ["PIGWEED_PIP_INDEX_URL"]`` on ``pip.parse``. Enterprise
  environments redirect fetches to an authenticated mirror in ``.bazelrc``
  without editing build files:

  .. code-block:: output

     # .bazelrc
     common --repo_env=PIGWEED_PIP_INDEX_URL=https://<mirror>/simple
     common --credential_helper=<mirror-host>=%workspace%/tools/cred_helper

  ``PIGWEED_PIP_INDEX_URL`` applies only to Pigweed's own ``pip.parse``.
  Because ``rules_python`` 2.4+ ignores ``pip.default`` outside the root
  module, your root ``MODULE.bazel`` must also call ``pip.default`` to map
  ``none_any_mcu`` and set a fallback ``index_url`` for any transitive
  ``pip.parse`` that omits ``experimental_index_url``. (For Python
  interpreters, see *Prebuilt runtimes and rule toolchains* below.)
* **Consumer vs. dev split**: Consumer build, code-generation, and host
  library packages (``@pigweed_python_packages``) are exposed via a thin
  ``pw_py_packages`` wrapper extension (``pw_build/pw_py_packages_extension.bzl``)
  rather than binding ``pip`` directly in the Core Module File. Upstream Pigweed
  resolves ``@pigweed_python_packages`` via ``override_repo`` in the Resolution
  Module File, separated from upstream developer tools (such as ``sphinx``,
  ``mypy``, and ``pylint``) in the Dev Module File. Independent ``pip``
  consumers avoid hub collisions, and builds that do not use Pigweed Python
  never evaluate ``pip``.
* **Consistent override_repo binding**: Downstream projects that use
  Pigweed's Python dependencies—whether via root ``pip.parse`` (against
  Pigweed's lockfiles or their own) or a local wheelhouse—bind
  ``pigweed_python_packages`` uniformly with ``override_repo``:

  .. code-block:: bazel

     pw_py_packages = use_extension(
         "@pigweed//pw_build:pw_py_packages_extension.bzl",
         "pw_py_packages_extension",
     )
     override_repo(
         pw_py_packages,
         pigweed_python_packages = "project_python_packages",
     )

Prebuilt binaries and toolchains (CIPD)
=======================================
Pigweed fetches prebuilt host binaries and cross-compilation toolchains
(Clang/LLVM, Arm GCC, Rust, sysroots, and host utilities) through three module
extensions—``cipd`` (:cs:`pw_env_setup/bazel/cipd/defs.bzl`),
``pw_cxx_toolchain`` (:cs:`pw_toolchain/cc/pw_cxx_toolchain.bzl`), and
``pw_rust`` (:cs:`pw_toolchain/rust/extensions.bzl`):

* **Hardened CIPD default**: Package declarations pin immutable,
  content-addressed SHA-256 instance IDs backed by SLSA build provenance rather
  than mutable tags. Consumer packages use ``cipd_ext``, while upstream-only
  formatters, analyzers, and emulators use ``cipd_dev_ext``
  (``dev_dependency = True``) so downstream projects only fetch toolchains and
  tools required by their active target platforms.
* **Non-CIPD escape hatch**: Environments that supply custom toolchains or
  cannot run CIPD can avoid bootstrapping ``@cipd_client`` in either of two
  ways:

  * **Register your own C/C++ toolchain**: Declare and register your own
    ``cc_toolchain`` in the root ``MODULE.bazel`` instead of registering
    ``@pigweed//pw_toolchain/...`` toolchains. Because Bazel instantiates CIPD
    repositories lazily, ``@cipd_client`` is never fetched when no selected
    toolchain or tool target relies on CIPD.
  * **Override Pigweed's CIPD repositories**: When reusing
    ``@pigweed//pw_toolchain/host_clang`` offline, override every CIPD-backed
    repository active for the build—on Linux host builds, both
    ``llvm_toolchain`` (on ``pw_cxx_toolchain``) and ``"pigweed.linux_sysroot"``
    (on ``cipd`` via Starlark dict unpacking)—and ensure local repositories
    provide the expected ``DirectoryInfo`` targets (plus override or avoid
    Arm/Zephyr toolchains, ``pw_rust``, or ``@bloaty`` if built):

    .. code-block:: bazel

       local_repository = use_repo_rule(
           "@bazel_tools//tools/build_defs/repo:local.bzl",
           "local_repository",
       )
       local_repository(
           name = "local_llvm_toolchain",
           path = "third_party/toolchains/llvm",
       )
       local_repository(
           name = "local_linux_sysroot",
           path = "third_party/toolchains/sysroot",
       )

       pw_cxx_toolchain = use_extension(
           "@pigweed//pw_toolchain/cc:pw_cxx_toolchain.bzl",
           "pw_cxx_toolchain",
       )
       override_repo(pw_cxx_toolchain, llvm_toolchain = "local_llvm_toolchain")

       cipd_ext = use_extension(
           "@pigweed//pw_env_setup/bazel/cipd:defs.bzl",
           "cipd",
       )
       override_repo(cipd_ext, **{"pigweed.linux_sysroot": "local_linux_sysroot"})

Go modules (go.mod)
===================
Pigweed manages Go dependencies with ``gazelle``'s ``go_deps`` extension, using
:cs:`go.mod` and :cs:`go.sum`. ``go_deps`` runs MVS across all Bazel modules and
verifies downloads against the SHA-256 ``h1:`` checksums in :cs:`go.sum`.

You can redirect Go module downloads to a mirror or offline directory with
``--repo_env=GOPROXY=...`` without editing build files. Contributor-only Go
tools remain in the Dev Module File, and Go targets and formatters share one
``go_sdk`` toolchain.

Java and Android packages (Maven)
=================================
Pigweed manages JVM libraries with ``rules_jvm_external`` through
``@pigweed_maven_deps``. Artifacts are pinned in ``maven_install.json`` with
``strict_visibility = True``, allowing Bazel to download verified JARs directly
rather than invoking unpinned external Maven resolution subprocesses, while
catching undeclared transitive imports.

Pigweed's default ``maven.install`` configuration is declared in the Resolution
Module File through a ``pw_maven_deps`` wrapper extension, while test JARs are
in the Dev Module File. Projects that do not build Java skip Maven evaluation
entirely. Java and Android consumers can override ``@pigweed_maven_deps`` with
``override_repo(pw_maven_deps, ...)``—for example, to select the ``-android``
variant of ``guava``—or mirror downloads with ``--downloader_config``.

JavaScript and TypeScript (pnpm)
================================
Pigweed manages Node packages with ``aspect_rules_js`` and ``pnpm``. Packages
are pinned in ``pnpm-lock.yaml`` with SHA-512 digests, paired with
``pnpm-workspace.yaml`` lifecycle-script allowlists (``allowBuilds``) and
release-age policies (``minimumReleaseAge``).

All Node rules (``rules_nodejs``, ``aspect_rules_js``, ``aspect_rules_esbuild``)
and toolchains are declared in the Dev Module File, so downstream firmware
builds never download Node toolchains or JavaScript bundlers. Projects behind a
corporate proxy can redirect registry requests with ``--downloader_config`` (or
configure ``npm.npm_translate_lock`` to read a ``.npmrc``).

Prebuilt runtimes and rule toolchains
=====================================
Some Bazel rulesets download runtimes or build helpers outside CIPD, such as
``python.toolchain`` (from GitHub and ``releases.astral.sh``), ``go_sdk``,
``node.toolchain``, ``remotejdk``, ``prebuilt_protoc``, and
``rules_probe_rs``.

Runtimes required only for Pigweed linting, documentation, or hardware tests
belong in the Dev Module File so downstream builds skip them. For active
runtimes, you can redirect download URLs through PBR or
``--downloader_config``. You can also pin custom Python interpreter archives
with ``python.single_version_override`` or register custom toolchains in your
root ``MODULE.bazel``.

Vendor and platform SDKs
========================
Silicon HALs, board support packages, and platform SDKs are typically not
distributed through public language package registries. Consumer HALs and C/C++
libraries are hosted in PBR with reviewed ``BUILD.bazel`` overlays, patches,
and SHA-256 digests, while contributor-only SDKs (such as Fuchsia) remain in the
Dev Module File.

Configurable hardware and SDK bindings follow the same wrapper extension and
``override_repo`` pattern as Rust, Python, and Maven. For example,
``pw_zephyr_config`` (:cs:`zephyr/config/pw_zephyr_config.bzl`) exposes
``@kconfig``, ``@zephyr``, and ``@zephyr_version``.

Enforcing zero-network builds
=============================
Air-gapped CI pipelines and network-isolated sandboxes can deterministically
verify zero external network access—and block unvetted package names at
resolution time—by combining a local PBR checkout, repository overrides, and
Bazel's downloader controls:

.. code-block:: output

   # .bazelrc
   common --registry=file://%workspace%/third_party/pigweed_registry
   common --incompatible_autoload_externally=
   common --repository_disable_download
   common --downloader_config=%workspace%/bazel/offline_downloader.cfg

.. code-block:: output

   # bazel/offline_downloader.cfg
   block *

Because ``--repository_disable_download`` rejects ``http_archive`` fetches
(even for ``file://`` archive URLs) on a cold cache, cold zero-network builds
require ``"type": "local_path"`` or local ``"type": "git_repository"`` PBR
entries (alongside vendored or local crate, wheel, and toolchain repositories)
or a pre-populated ``--repository_cache`` / ``--distdir``.

On workstations and connected CI builds, you can also configure a host
allowlist in ``--downloader_config`` (``allow <host>`` followed by ``block *``)
and run presubmit checks on ``MODULE.bazel`` and lockfiles to catch unapproved
URLs.

Bazel's downloader flags only restrict HTTP fetches performed by Bazel itself.
Repository rules that invoke external subprocesses (such as ``cipd``,
``git_repository``, ``go mod download``, or unpinned ``maven.install`` calls)
bypass ``block *``. Complete zero-network enforcement therefore requires running
CI in an environment with network access disabled (such as an isolated
container).

Ecosystem summary
=================
The table below summarizes the repository bindings, default sources, integrity
controls, and override mechanisms across Pigweed's dependency ecosystems:

.. list-table::
   :header-rows: 1

   * - Ecosystem
     - Repository / extension
     - Default source and integrity
     - Custom / offline override
   * - **Bzlmod**
     - ``bazel_dep()`` in the Core Module File (``MODULE.bazel``)
     - Pigweed Bazel Registry (PBR) + static archive mirror (public BCR
       disabled); SHA-256 ``integrity`` + registry patches
     - Root version pins against PBR, or custom/mirrored registry
       (``--registry=file:///path/to/pbr``)
   * - **crates.io**
     - ``@rust_crates`` (``pw_rust_crates_extension``)
     - ``crate.from_cargo`` in the Resolution Module File; SHA-256
       ``Cargo.lock`` + ``cargo deny`` audits
     - Root ``Cargo.toml`` or vendored crate repo via
       ``override_repo(pw_rust_crates, ...)`` (``crates_std`` /
       ``crates_no_std`` or ``rust_crates``)
   * - **PyPI**
     - ``@pigweed_python_packages`` (``pw_py_packages_extension``)
     - ``https://pypi.org/simple`` via ``pip.parse`` in the Resolution Module
       File; SHA-256 hash-pinned lockfiles + ``--no-index --no-build-isolation``
     - Proxy via ``PIGWEED_PIP_INDEX_URL``, root ``pip.parse``, or local
       wheelhouse via ``override_repo(pw_py_packages, ...)``
   * - **CIPD**
     - ``pw_cxx_toolchain``, ``pw_rust``, ``cipd``
     - Hardened CIPD packages; content-addressed SHA-256 instance IDs + SLSA
       provenance
     - Custom ``cc_toolchain`` registration, toolchain tag overrides, or local
       repos via ``override_repo(...)`` on active CIPD extensions
   * - **Go**
     - ``go_deps``, ``go_sdk``
     - :cs:`go.mod` + SHA-256 :cs:`go.sum` ``h1:`` checksums
     - ``--repo_env=GOPROXY=...`` or custom ``go_sdk`` / ``override_repo``
   * - **Maven (JVM)**
     - ``@pigweed_maven_deps`` (``pw_maven_deps``)
     - Pinned ``maven_install.json`` + ``strict_visibility = True``
     - ``override_repo(pw_maven_deps, ...)`` or ``--downloader_config``
   * - **JS / TS (pnpm)**
     - ``pnpm``, ``aspect_rules_js`` (Dev Module File)
     - ``pnpm-lock.yaml`` (SHA-512 digests) + ``pnpm-workspace.yaml``
       (``allowBuilds``, release-age policies)
     - Internal npm registry (``--downloader_config`` or repo ``.npmrc``) or
       local store; skipped downstream
   * - **Runtimes & SDKs**
     - ``python.toolchain``, ``remotejdk``, ``prebuilt_protoc``,
       ``pw_zephyr_config``
     - PBR overlays, rule checksums, or upstream CIPD
     - ``--downloader_config`` host rewrites,
       ``python.single_version_override``, PBR overlays, or ``override_repo``

-------------------------------
Operating across user workflows
-------------------------------
Upstream Pigweed developers
===========================
Upstream Pigweed developers work directly at the Pigweed repository root using
standard ``bazelisk build //...`` and ``bazelisk test //...`` commands. Because
Pigweed is the root module, Bazel evaluates the Core Module File, Resolution
Module File, and Dev Module File together—giving upstream Pigweed developers
and IDE language servers full access to linters, documentation builders, and
hardware test runners.

Presubmit CI continuously builds ``@pigweed`` as an external ``bazel_dep`` via
:cs:`pw_build/bazel_tests/non_root_test` to catch any public target that
accidentally references a ``dev_dependency`` repository or root-only label.

Downstream product developers
=============================
Downstream developers building a shipping product declare
``bazel_dep(name = "pigweed", ...)`` in their product root ``MODULE.bazel``.
Bazel automatically ignores Pigweed's Resolution Module File and Dev Module
File, supporting fresh-rolling, slow-rolling, and air-gapped workflows without
forking ``@pigweed``:

* **Fresh-dependency workflow**: Point ``.bazelrc`` at PBR, bind
  ``pip.parse`` and ``crate.from_cargo`` in your product root ``MODULE.bazel``
  to Pigweed's exported lockfile labels (``@pigweed//pw_env_setup/py:...`` and
  ``@pigweed//third_party/crates_io/...``) via ``override_repo(pw_py_packages,
  ...)`` and ``override_repo(pw_rust_crates, ...)``, and roll ``@pigweed`` on a
  regular cadence. Vetted module updates and ``source.json`` patches apply
  automatically without local patch maintenance.
* **Controlled-cadence workflow**: Point ``.bazelrc`` at PBR while pinning
  ``@pigweed``, exact module versions (``MODULE.bazel`` and
  ``MODULE.bazel.lock``), ``Cargo.lock``, Python lockfiles, and toolchain
  digests in the product root so your team can advance versions on its own
  qualification schedule without maintaining a separate registry.
* **Custom-registry or air-gapped workflow**: Downstream organizations that
  require offline builds or proprietary modules can mirror PBR
  (``--registry=file://...``) or layer their own registry, register custom
  ``cc_toolchain`` targets, or swap ``@rust_crates``,
  ``@pigweed_python_packages``, and CIPD repositories uniformly via
  ``override_repo``.

Downstream platform builders (such as OpenPRoT and custom SDKs)
===============================================================
Downstream developers building a reusable platform on top of Pigweed—such as
`OpenPRoT <https://github.com/OpenPRoT/openprot>`__ or an internal silicon
or product-line SDK—must support standalone development at the platform root
while allowing their own downstream developers to control final dependency
versions and overrides.

Platform repositories achieve this by **mirroring Pigweed's architecture**:

#. **Use PBR directly or layer a platform registry**: Platform projects can
   rely directly on PBR, or optionally layer a platform Bazel registry ahead of
   PBR (``common --registry=<platform-registry>`` followed by
   ``common --registry=<pbr>``) when adding platform-specific modules or
   patches. Any patches in ``source.json`` propagate automatically to
   downstream builds.
#. **Separate Core, Resolution, and Dev Module Files**: The platform's Core
   Module File (``MODULE.bazel``) declares ``@pigweed`` and the platform's own
   minimum consumer ``bazel_dep()`` versions, while placing standalone lockfile
   bindings in its Resolution Module File (``bazel/resolve.MODULE.bazel``) and
   platform-only test/lint tools in its Dev Module File
   (``bazel/dev.MODULE.bazel``). (If publishing releases to a Bazel registry
   rather than consuming source or Git overrides, strip the two ``include()``
   lines as described earlier.)
#. **Expose overridable package repositories and extensions**: Platform-specific
   crates or Python dependencies use wrapper extensions whose default
   ``crate.from_cargo`` and ``pip.parse`` bindings live in the platform's
   Resolution Module File. When a downstream product integrates both
   ``@platform`` and ``@pigweed``, only the product's root bindings execute,
   wiring one top-level lockfile or offline mirror across all three tiers via
   ``override_repo``.

----------------------------
Package lifecycle operations
----------------------------
The sections below summarize how maintainers add, update, override, and remove
dependencies across Pigweed and downstream workspaces.

Adding a package
================
#. **Classify scope**: Determine whether the package is required by downstream
   consumers of public targets (**non-dev**) or only for developing, testing, or
   documenting the current repository (**dev-only**).
#. **Add and verify the dependency**:

   * **Bzlmod**: Add the vetted module version, ``BUILD.bazel`` overlay (if
     needed), patches, and SHA-256 archive ``integrity`` entry to PBR, then
     declare ``bazel_dep()`` in the Core Module File (non-dev) or Dev Module
     File (dev-only).
   * **crates.io**: Add the crate to the non-dev or ``_dev`` ``Cargo.toml``,
     run ``cargo deny check``, and regenerate the ``@rust_crates`` alias file
     (``alias_hub.BUILD``).
   * **PyPI**: Add the requirement to the non-dev or dev requirements file and
     regenerate the SHA-256 hash-pinned platform lockfiles.
   * **CIPD**: Declare the SHA-256 package digest in ``cipd_ext`` (non-dev) or
     ``cipd_dev_ext`` (dev-only).
   * **Go**: Update :cs:`go.mod` and :cs:`go.sum`.
   * **Maven**: Declare the artifact coordinate and regenerate
     ``maven_install.json``.
   * **pnpm**: Update ``package.json`` and regenerate ``pnpm-lock.yaml``.

Updating a package
==================
* **Upstream Pigweed and fast-rolling downstream projects**: Admit the new
  version to PBR or regenerate the lockfile (``MODULE.bazel.lock``,
  ``Cargo.lock``, Python lockfiles, :cs:`go.sum`, ``maven_install.json``, or
  ``pnpm-lock.yaml``), bump the minimum ``bazel_dep()`` floor in
  ``MODULE.bazel`` only if the code requires newer APIs, and verify host,
  target, and non-root CI builds.
* **Controlled-cadence projects**: Update pinned versions in your root
  ``MODULE.bazel`` and lockfiles directly against PBR (or promote versions into
  an optional internal registry) on your qualification branch. If an updated
  library requires a newer transitive version than your root pins allow, Bazel's
  MVS reports the exact version constraint mismatch immediately during module
  resolution.

Swapping or overriding a package
================================
* **Bzlmod**: Serve a patched or custom module version from a higher-priority
  ``--registry`` entry in ``.bazelrc``, or use ``single_version_override`` /
  ``archive_override`` / ``local_path_override`` in the root ``MODULE.bazel``
  for local testing.
* **Language packages, CIPD, and runtimes**: Use the extension
  ``override_repo`` hooks, ``--repo_env=PIGWEED_PIP_INDEX_URL=...``,
  ``--repo_env=GOPROXY=...``, ``--downloader_config`` host rewrites, or custom
  toolchain options from *Ecosystem summary* above.

Removing a package
==================
Remove the entry from ``MODULE.bazel`` (or ``bazel/dev.MODULE.bazel``) and its
upstream manifest—such as ``Cargo.toml``, requirements files, ``cipd`` tags,
:cs:`go.mod`, ``maven.install``, or ``package.json``—then regenerate the
lockfiles and drop any PBR patches that are no longer needed.
