.. _docs-bazel-ecosystems-rust:

=======================
Rust crates (crates.io)
=======================
Pigweed manages third-party Rust crates with ``rules_rust``
(``crate_universe``) behind ``@rust_crates``, supporting both host ``std`` and
bare-metal ``no_std`` targets. Downstream Bazel projects that build Pigweed's
Rust libraries can either reuse Pigweed's crate lockfiles or substitute their
own Cargo workspace without modifying Pigweed.

This guide is part of Pigweed's :ref:`docs-dependencies-architecture` (see
:ref:`docs-bazel-ecosystems` for other package sources and
:ref:`module-pw_third_party_crates_io` for Cargo workspace files and
``no_std`` constraints).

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

-------------------------------------
Adding, updating, and removing crates
-------------------------------------
#. Update the consumer (``crates_std`` or bare-metal ``crates_no_std``) or dev
   Cargo workspace with ``cargo add``, ``cargo update``, or ``cargo rm``.
#. Run ``cargo deny check`` and regenerate
   :cs:`third_party/crates_io/rust_crates/alias_hub.BUILD` following
   :ref:`module-pw_third_party_crates_io`.
#. Refresh ``MODULE.bazel.lock`` with
   ``bazelisk mod deps --lockfile_mode=update`` and test affected Rust targets.

--------------------
Downstream overrides
--------------------
To bring your own crates or build offline, override ``crates_std`` and
``crates_no_std`` with your Cargo repositories in your root ``MODULE.bazel``
(or override ``rust_crates`` to swap out the whole alias repository):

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
