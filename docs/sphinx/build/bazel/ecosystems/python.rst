.. _docs-bazel-ecosystems-python:

======================
Python packages (PyPI)
======================
Pigweed manages third-party Python packages—used by host tools, code
generators, and tests—with ``rules_python`` (``pip.default`` and ``pip.parse``)
behind ``@pigweed_python_packages``. Downstream Bazel projects can reuse
Pigweed's hash-pinned lockfiles, route downloads through an internal PyPI
mirror, or substitute their own Python package repository.

This guide is part of Pigweed's :ref:`docs-dependencies-architecture` (see
:ref:`docs-bazel-ecosystems` for other package sources and
:ref:`docs-bazel-ecosystems-runtimes-sdks` for Python interpreter toolchains).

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
#. Update :cs:`pw_env_setup/py/pw_env_setup/virtualenv_setup/constraint.list`
   (and the module's ``setup.cfg``) for consumer packages, or
   :cs:`pigweed_upstream_requirements.txt
   <main:pw_env_setup/py/pw_env_setup/virtualenv_setup/pigweed_upstream_requirements.txt>`
   for upstream-only tools.
#. Regenerate the constraint-hash and requirements lockfiles defined in
   :cs:`pw_env_setup/py/BUILD.bazel` (or trigger Gerrit's
   ``pigweed-{linux,mac-arm,windows}-python-constraints`` tryjobs for cross-OS
   hashes):

   .. code-block:: console

      $ bazelisk run //pw_env_setup/py:constraint_hashes.update
      $ bazelisk run //pw_env_setup/py:upstream_requirements_lock.update

#. Refresh ``MODULE.bazel.lock`` with
   ``bazelisk mod deps --lockfile_mode=update`` and test affected targets
   (``bazelisk test //pw_env_setup/py/... //pw_build/py/...``).

--------------------------------
Downstream overrides and mirrors
--------------------------------
* **Use a PyPI mirror**: Set ``PIGWEED_PIP_INDEX_URL`` and an optional
  credential helper in ``.bazelrc``:

  .. code-block:: output

     # .bazelrc
     common --repo_env=PIGWEED_PIP_INDEX_URL=https://<mirror>/simple
     common --credential_helper=<mirror-host>=%workspace%/tools/cred_helper

  Declare ``pip.default`` in your root ``MODULE.bazel`` if your project calls
  ``pip.parse`` or builds ``@pigweed_python_packages`` under bare-metal
  platforms such as ``@platforms//os:none``.

* **Override the Python package repository**: Replace
  ``pigweed_python_packages`` in your root ``MODULE.bazel``:

  .. code-block:: bazel

     pip = use_extension("@rules_python//python/extensions:pip.bzl", "pip")
     pip.default(index_url = "https://pypi.org/simple")
     pip.parse(
         hub_name = "my_python_packages",
         python_version = "3.14",
         requirements_lock = "//:requirements_lock.txt",
     )
     use_repo(pip, "my_python_packages")

     pw_py_packages = use_extension(
         "@pigweed//pw_build:pw_py_packages_extension.bzl",
         "pw_py_packages_extension",
     )
     override_repo(
         pw_py_packages,
         pigweed_python_packages = "my_python_packages",
     )
