.. _module-pw_target_runner-python:

======
Python
======
.. pigweed-module-subpage::
   :name: pw_target_runner

The ``pw_target_runner`` Python package provides lightweight launcher helpers
for target-specific unit test clients and servers backed by the Go
``pw_target_runner_client`` and ``pw_target_runner_server`` binaries.

-------------
Bazel targets
-------------
The Go client and server binaries are exposed as ``pw_py_importable_runfile``
targets so Bazel Python tools can locate them reliably without hardcoding
runfiles paths:

* ``//pw_target_runner/go/cmd:client_runfile``
  (import path ``pw_target_runner.client_runfile``)
* ``//pw_target_runner/go/cmd:server_runfile``
  (import path ``pw_target_runner.server_runfile``)

Target tooling can depend on the full package or only the side it needs:

* ``//pw_target_runner/py:client`` — client launcher helpers and
  ``client_runfile`` only.
* ``//pw_target_runner/py:server`` — server launcher helpers, text-proto config
  generation, and ``server_runfile`` only.
* ``//pw_target_runner/py:pw_target_runner`` — umbrella target providing both
  ``client`` and ``server``.

Outside Bazel (for example in GN or bootstrapped environments), the helpers
fall back to ``pw_target_runner_client`` and ``pw_target_runner_server`` on
``PATH``.

-------------
API reference
-------------

pw_target_runner.client
=======================
.. automodule:: pw_target_runner.client
   :members:
     DEFAULT_CLIENT_COMMAND,
     create_argument_parser,
     launch_client,
     main,
     resolve_client_command

pw_target_runner.server
=======================
.. automodule:: pw_target_runner.server
   :members:
     DEFAULT_SERVER_COMMAND,
     RunnerEntry,
     create_argument_parser,
     escape_textproto,
     generate_runner,
     generate_server_config,
     launch_server,
     main,
     resolve_server_command
