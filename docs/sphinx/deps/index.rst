.. _docs-dependencies:

============
Dependencies
============
.. note::

   Pigweed's dependency architecture is actively rolling out. This page
   describes the target end state; see :ref:`docs-dependencies-roadmap` for
   what is live at ``HEAD`` today.

Modern projects combine C/C++ libraries, Rust crates, Python, Go, Java,
JS/TS packages, vendor SDKs, and compilers. Ad-hoc dependency management
creates supply-chain risk, security toil, and integration overhead.

Multi-layer projects face recurring supply-chain, upgrade-cadence, and
isolation challenges that Pigweed's dependency model is designed to solve.

Three core concepts define this model:

* A **manifest** lists the direct dependencies and minimum compatible versions a
  project or library expects.
* A **lockfile** records the exact versions and cryptographic hashes used for a
  reproducible build.
* A **registry** is a catalog that hosts package metadata (and often source
  archives and patches) that a build system uses to fetch dependencies.

---------------------------------
Why dependency management is hard
---------------------------------
Supply chain security and project control
=========================================
Product teams are accountable for everything that ships in a release and every
tool that runs during a build:

* **Provenance and auditing**: Security frameworks such as `SLSA
  <https://slsa.dev/>`__ (Supply-chain Levels for Software Artifacts) and
  Software Bills of Materials (SBOMs) set strict audit rules. Teams must track
  cryptographic hashes, build provenance, and licenses for every archive and
  prebuilt binary.
* **Local patches and vendor SDKs**: Projects frequently need to patch a library
  for target hardware, substitute a vendor-qualified SDK, or route downloads
  through an internal artifact proxy without forking upstream build files.
* **Offline builds**: Regulated industries, factory lines, and sandboxed AI
  agent environments often run with little or no internet access. Every
  dependency must support offline mirroring, and teams must be able to block
  public registries so builds cannot pull unapproved packages.
* **Centralized vs. distributed vulnerability management**: Maintaining private
  forks forces every project to track advisories and backport fixes alone.
  Centralizing dependency curation cuts duplicated triage and lets maintainers
  quarantine a compromised package across all builds at once.

Different teams update on different schedules
=============================================
Updating one library often bumps shared indirect (transitive) dependencies
unexpectedly, potentially triggering new security and license reviews.

Projects also upgrade on different schedules:

* **Active development projects** update dependencies frequently so upgrades
  stay small and bug fixes or security patches land quickly.
* **Release and regulated branches** (certified products, hardware bring-up
  lines, and long-term support branches) hold versions steady and upgrade only
  when explicitly validated for a release.

A good dependency model must **keep release branches frozen without blocking
active teams from taking routine updates**.

Multi-tier platforms
====================
Projects rarely contain only one library and one shipping product. Teams often
build an **intermediate platform** (such as `OpenPRoT
<https://github.com/OpenPRoT/openprot>`__ or a silicon vendor SDK) on top of
Pigweed and deliver that platform to product teams:

.. mermaid::

   flowchart TD
       Product["Product Firmware"]
       Platform["Intermediate Platform"]
       Pigweed["Foundational SDK"]
       External["Resolved Packages"]

       Product -->|"depends on"| Platform
       Platform -->|"depends on"| Pigweed
       Product ==>|"sets lockfiles &amp; mirrors"| External
       Platform -.->|"min versions only"| External
       Pigweed -.->|"min versions only"| External

       style Product fill:#e8f0fe,stroke:#1967d2,color:#174ea6
       style Platform fill:#f8f9fa,stroke:#5f6368,color:#202124
       style Pigweed fill:#f8f9fa,stroke:#5f6368,color:#202124
       style External fill:#f8f9fa,stroke:#5f6368,color:#202124

*(Dependency control across tiers: highlighted root firmware sets concrete
lockfiles and mirrors; lower layers declare minimum compatible versions only.)*

Supporting all three tiers from one repository creates three competing needs:

* **Standalone and library modes**: An intermediate platform must test on its
  own for platform contributors, yet behave like a plain library when a product
  consumes it.
* **Upward patch flow**: Security and portability fixes needed by Pigweed or an
  intermediate platform must reach top-level products automatically without
  manual cherry-picks.
* **No unnecessary dependency leakage**: Upstream-only dependencies—such as
  linters, doc builders, test libraries, and unused toolchains—must stay out
  of downstream builds. Otherwise, consumers inherit extra third-party
  maintenance, auditing, and CI overhead for software they never use.

-----------------
Design principles
-----------------
Pigweed's design rests on five build-system-agnostic principles:

* **Separate library needs from project policy**: Library manifests declare
  minimum compatible versions, while top-level projects set exact lockfile
  versions, patches, and mirrors. Separating them avoids forks and lets tiers
  compose cleanly.
* **Keep graph checks, fetch lazily**: Validate version constraints across the
  full graph, and download archives only for the targets you build.
* **Isolate development dependencies from consumers**: Keep upstream-only
  tools, doc builders, and test dependencies out of public library manifests
  and enforce that split in CI so consumers never download, audit, or maintain
  unused software.
* **Curate source modules in one reviewed registry**: Contribute fixes upstream
  where practical, and publish vetted build-system source modules (with
  reviewed patches and historical versions) through a curated registry. This
  centralizes source-module allowlists and security triage without blocking
  frozen release branches. Language packages and prebuilt binaries still come
  from their own package repositories, internal mirrors, or binary services
  such as CIPD.
* **Hash-verify artifacts and refer to ecosystems by name**: Check every
  archive and binary by cryptographic hash, and refer to language package sets
  and toolchains by configurable names rather than hardcoded URLs so top-level
  projects can use internal mirrors, share one lockfile, or build offline.

-----------------
Who controls what
-----------------
.. list-table::
   :header-rows: 1

   * - Layer
     - What it controls
   * - **Foundational library (Pigweed)**
     - Minimum compatible versions in its public manifest, shared patches in
       the curated registry, and standalone defaults and dev tools used only
       when building Pigweed directly.
   * - **Intermediate platform**
     - Minimum compatible versions for platform dependencies in its public
       manifest, optional layered patches or registries, and standalone defaults
       and dev tools for platform contributors.
   * - **Product project**
     - Final versions and lockfiles across every layer (using Pigweed defaults
       out of the box, or custom mirrors, vendored packages, and toolchains).

---------------
Explore further
---------------
.. grid:: 2

   .. grid-item-card:: :octicon:`workflow` Dependency architecture
      :link: docs-dependencies-architecture
      :link-type: ref
      :class-item: sales-pitch-cta-primary

      See how Pigweed implements its modular ``MODULE.bazel`` architecture,
      supports upstream, product, and platform workflows, and documents each
      integration in the external package and toolchain guides.

   .. grid-item-card:: :octicon:`milestone` Roadmap & status
      :link: docs-dependencies-roadmap
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      Review what is live in Pigweed today, current limitations, and the
      upcoming milestones to complete the architecture.

.. toctree::
   :maxdepth: 1
   :hidden:

   self
   Architecture <architecture>
   Roadmap & status <roadmap>
