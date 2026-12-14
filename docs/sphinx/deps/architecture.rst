.. _docs-dependencies-architecture:

=======================
Dependency architecture
=======================
This page describes Pigweed's Bazel architecture for managing external
dependencies across upstream builds, downstream products, and platform SDKs.
See :ref:`docs-bazel-ecosystems` for per-source workflows,
:ref:`docs-dependencies` for design principles, and
:ref:`docs-bazel-dependencies` for Bzlmod basics.

.. note::

   This architecture is actively rolling out. This page describes Pigweed's
   target end state; see :ref:`docs-dependencies-roadmap` for what is live at
   ``HEAD`` today.

---------------------
Architecture overview
---------------------
Pigweed implements the principles in :ref:`docs-dependencies` in Bazel by
splitting its root ``MODULE.bazel`` into three role-based files, pulling
curated Bazel modules from the **Pigweed Bazel Registry (PBR)** instead of the
public Bazel Central Registry (``bcr.bazel.build``), and exposing language
packages and toolchains through overridable module extensions:

.. mermaid::

   flowchart TD
       Up["Upstream Pigweed Root"]
       Down["Downstream Root<br/>(Platform or Product)"]

       subgraph PW["@pigweed"]
           direction LR
           Dev["Dev Module File<br/>bazel/dev.MODULE.bazel<br/>Upstream-only tools &amp; pnpm"]
           Res["Resolution Module File<br/>bazel/resolve.MODULE.bazel<br/>Default Cargo, pip, and Maven repositories"]
           Mod["Core Module File<br/>MODULE.bazel<br/>Consumer bazel_dep &amp; extensions"]
       end

       subgraph Eco["External Packages &amp; Toolchains"]
           direction LR
           Bzl["Layer 1: Bzlmod<br/>Pigweed Bazel Registry (PBR)<br/>and module graph"]
           Lang["Layer 2: Language Managers<br/>crates.io, PyPI, Go,<br/>Maven, and pnpm"]
           Bin["Layer 3: Binaries &amp; SDKs<br/>CIPD toolchains, rule runtimes,<br/>and vendor SDKs"]
       end

       Up -->|"activates"| Dev
       Up -->|"activates"| Res
       Up -->|"root module"| Mod
       Down -->|"bazel_dep(name = 'pigweed')<br/>ignores Dev &amp; Resolution"| Mod
       Mod --> Bzl
       Mod --> Lang
       Mod --> Bin

------------------------------
Modular MODULE.bazel structure
------------------------------
Pigweed joins its three module files at the root using Bazel's ``include()``
directive and isolates upstream tooling with ``dev_dependency = True`` and
root-only overrides:

* **Core Module File** (:cs:`MODULE.bazel`): Declares ``module(name =
  "pigweed")``, minimum consumer ``bazel_dep()`` versions, module extensions
  exposing overridable package and toolchain repositories, and ``include()``
  calls. Every downstream project evaluates this file.
* **Resolution Module File** (:cs:`bazel/resolve.MODULE.bazel`): Holds
  root-only overrides plus dev-scoped ``crate.from_cargo``, ``pip``, and
  ``maven.install`` repositories wired with ``override_repo``. Downstream
  projects cannot ``include()`` this file directly; pass ``@pigweed//...``
  lockfile targets into your own root ``MODULE.bazel`` to reuse Pigweed's
  defaults.
* **Dev Module File** (:cs:`bazel/dev.MODULE.bazel`): Holds
  ``bazel_dep(..., dev_dependency = True)``, dev-only extensions (including
  JavaScript and TypeScript rules and tools), and toolchains required only to
  develop, lint, test, and document Pigweed itself.

.. code-block:: bazel

   # Core Module File (MODULE.bazel: works both at Pigweed's root and as @pigweed)
   module(name = "pigweed")

   bazel_dep(name = "bazel_skylib", version = "1.9.0")
   bazel_dep(name = "platforms", version = "1.1.0")
   bazel_dep(name = "rules_cc", version = "0.2.22")

   include("//bazel:resolve.MODULE.bazel")
   include("//bazel:dev.MODULE.bazel")

Bazel allows ``include()`` only in the root module or under a non-registry
override (such as ``git_override`` or ``local_path_override``). Registry
packaging therefore strips both ``include()`` lines when publishing ``@pigweed``
to the PBR. :cs:`pw_build/py/module_bazel_leak_test.py` enforces these per-file
boundaries in CI.

Stub extensions for downstream loadability
==========================================
A ``load()`` from a ``dev_dependency = True`` module fails when ``@pigweed``
is consumed as an external dependency. To keep public ``BUILD.bazel`` files
loadable without pulling dev-only rulesets into consumer builds, Pigweed wraps
optional build integrations behind minimal stub module extensions. Downstream
builds evaluate only the lightweight stub unless a project opts in by
overriding it with ``override_repo`` (for example, overriding
``@pw_fuzzing_rules`` to enable fuzz tests; see
:ref:`module-pw_fuzzer-guides-using_libfuzzer`).

-------------------------------
Package and toolchain hierarchy
-------------------------------
Pigweed groups its external dependencies into three layers: the core **Bazel
module graph**, **language package managers**, and **binaries, toolchains,
runtimes, and SDKs**. See :ref:`docs-bazel-ecosystems` for per-source workflows
and :ref:`docs-bazel-ecosystems-rubric` for capability definitions.

.. list-table::
   :header-rows: 1

   * - Layer
     - Source
     - Repository / extension
     - Details and tasks
   * - Layer 1
     - **Bzlmod**
     - ``bazel_dep()`` via the PBR and Core/Resolution/Dev split
     - :ref:`docs-bazel-ecosystems-bzlmod`
   * - Layer 2
     - **crates.io (Rust)**
     - ``@rust_crates`` (``pw_rust_crates_extension``)
     - :ref:`docs-bazel-ecosystems-rust`
   * - Layer 2
     - **PyPI (Python)**
     - ``@pigweed_python_packages`` (``pw_py_packages_extension``)
     - :ref:`docs-bazel-ecosystems-python`
   * - Layer 2
     - **Go**
     - ``go_deps``
     - :ref:`docs-bazel-ecosystems-go`
   * - Layer 2
     - **Maven (JVM)**
     - ``@pigweed_maven_deps`` (``pw_maven_deps_extension``)
     - :ref:`docs-bazel-ecosystems-maven`
   * - Layer 2
     - **JS / TS (pnpm)**
     - ``@npm``, ``pnpm``, ``aspect_rules_js`` (Dev Module File)
     - :ref:`docs-bazel-ecosystems-pnpm`
   * - Layer 3
     - **Prebuilt binaries (CIPD)**
     - ``cipd`` (``cipd_ext``, ``cipd_dev_ext``)
     - :ref:`docs-bazel-ecosystems-cipd`
   * - Layer 3
     - **Compiler toolchains**
     - ``pw_cxx_toolchain``, ``pw_rust``
     - :ref:`docs-bazel-ecosystems-toolchains`
   * - Layer 3
     - **Runtimes & SDKs**
     - ``python.toolchain``, ``go_sdk``, ``remotejdk``, ``pw_zephyr_config``,
       hardware abstraction layers (HALs)
     - :ref:`docs-bazel-ecosystems-runtimes-sdks`

-------------------------------
Operating across user workflows
-------------------------------

Upstream Pigweed developers
===========================
Running ``bazelisk build //...`` or ``bazelisk test //...`` at the Pigweed root
evaluates all three module files together. Presubmit CI also builds
``@pigweed`` as an external ``bazel_dep`` via
:cs:`pw_build/bazel_tests/non_root_test` to catch public targets that reference
a ``dev_dependency`` repository or root-only label.

Downstream product developers
=============================
Declare ``bazel_dep(name = "pigweed", ...)`` in your root ``MODULE.bazel``
(Bazel ignores Pigweed's Resolution and Dev Module Files), then configure
``.bazelrc`` and ``MODULE.bazel`` for your workflow:

* **Track Pigweed defaults**: Point ``.bazelrc`` at the PBR and pass Pigweed's
  exported lockfiles into ``override_repo`` so ``@pigweed`` rolls pick up
  updated dependencies and PBR ``source.json`` patches automatically.
* **Pin fixed versions**: Point ``.bazelrc`` at the PBR while pinning
  ``@pigweed``, language lockfiles, and toolchain digests in your product root.
* **Mirror or build air-gapped**: Mirror the PBR locally or layer a private
  registry, and override package or toolchain repositories (such as
  ``@rust_crates`` or a custom ``cc_toolchain``) with ``override_repo``.

Downstream platform builders
============================
Reusable platforms built on Pigweed (such as `OpenPRoT
<https://github.com/OpenPRoT/openprot>`__ or vendor SDKs) can follow the same
Bazel layout:

#. **Layer registries**: Put a platform registry ahead of the PBR in
   ``.bazelrc`` (``common --registry=<platform-registry>`` before ``common
   --registry=<pbr>``) to ship platform-specific modules or patches.
#. **Split Core, Resolution, and Dev Module Files**: Keep ``@pigweed`` and
   consumer ``bazel_dep()`` entries in ``MODULE.bazel``, standalone lockfiles
   in ``bazel/resolve.MODULE.bazel``, and platform tools in
   ``bazel/dev.MODULE.bazel``. Strip ``include()`` lines when publishing to a
   registry.
#. **Expose overridable extensions**: Wrap platform-specific package or SDK
   repositories in module extensions with defaults in the Resolution Module
   File so product builds can override them with ``override_repo``.

-----------------------------
Enforcing zero-network builds
-----------------------------
Air-gapped CI pipelines and network-isolated environments can enforce zero
external network access by combining a local PBR checkout, repository
overrides, and Bazel's downloader controls:

.. code-block:: output

   # .bazelrc
   common --registry=file://%workspace%/third_party/pigweed_registry
   common --incompatible_autoload_externally=
   common --repository_disable_download
   common --downloader_config=%workspace%/bazel/offline_downloader.cfg

.. code-block:: output

   # bazel/offline_downloader.cfg
   block *

``--repository_disable_download`` rejects uncached archive downloads on an
empty cache. Cold zero-network builds therefore need local-directory
(``"type": "local_path"``) PBR entries—paired with local crates, wheels, and
toolchains—or a pre-populated Bazel download cache (``--repository_cache`` or
``--distdir``).

On connected builds, add host allowlists in ``--downloader_config`` (``allow
<host>`` followed by ``block *``) alongside lockfile checks to catch unapproved
URLs early.

Bazel's downloader flags do not cover every external tool invoked by repository
rules. To prove zero-network behavior in CI, **run builds inside a container
with no network access**.
