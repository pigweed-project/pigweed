.. _target-common-probe_rs_utils:

=========================
probe-rs target utilities
=========================
``targets/common`` provides shared host tooling and target boilerplate for
Pigweed boards that flash and run on-device unit tests with ``probe-rs``:

* ``//targets/common/py`` (``pw_probe_rs_target_utils``): Parameterized Python
  utilities for USB Virtual COM Port (VCP) detection, ``probe-rs``
  flashing/reset, and serial ``pw_unit_test`` execution backed by
  :ref:`module-pw_target_runner-python` and
  ``//pw_unit_test/py:serial_test_runner``.
* :cs:`targets/common/flash.bzl`: Shared ``flash_probe_rs_binary`` Bazel macro
  for generating runnable flash targets.
* :cs:`targets/common/freertos_unit_test_main.cc`: Shared FreeRTOS
  ``pw_unit_test`` entry point with configurable task stack size.

Use :ref:`target-stm32_nucleo_f103` as a complete reference implementation.

--------------------------------
Adding a probe-rs target wrapper
--------------------------------
To support a new board with ``pw_probe_rs_target_utils``, define a single
``ProbeRsTargetConfig`` for the board, add thin CLI wrapper modules that pass
that config to the shared helpers, and wire up the Bazel and GN build targets.

Step 1: Define ``ProbeRsTargetConfig``
======================================
Create a target Python package (for example
``targets/<board>/py/<board>_utils/__init__.py``) that extends ``__path__`` for
Bazel ``pw_py_importable_runfile`` modules and instantiates a
``ProbeRsTargetConfig``:

.. literalinclude:: /targets/stm32_nucleo_f103/py/stm32_nucleo_f103_utils/__init__.py
   :language: py
   :start-after: # the License.

For composite debug probes that expose multiple serial interfaces per probe
(such as TI XDS110), set ``preferred_interface_substrings`` and
``deprioritized_interface_substrings`` so ``detect_boards()`` selects the
application UART deterministically even when the host OS does not report USB
location strings:

.. code-block:: py

   BOARD_CONFIG = ProbeRsTargetConfig(
       board_name='TI LaunchPad MSPM0G3507',
       probe_name='XDS110',
       vendor_id=0x0451,
       product_ids=frozenset({0xBEF3, 0xBEF4}),
       default_product_id=0xBEF3,
       default_chip='MSPM0G3507',
       serial_flag='--xds-serial',
       default_server_port=34175,
       bazel_server_command=(
           'bazelisk run @pigweed//targets/ti_launchpad_mspm0/py:unit_test_server'
       ),
       runner_console_script='ti_launchpad_mspm0_unit_test_runner',
       runner_runfile_module=(
           'ti_launchpad_mspm0_utils.unit_test_runner_runfile'
       ),
       preferred_interface_substrings=('application/user uart',),
       deprioritized_interface_substrings=('auxiliary data port',),
   )

Configuration reference
-----------------------
.. autoclass:: pw_probe_rs_target_utils.config.ProbeRsTargetConfig
   :members:
   :undoc-members:

Step 2: Add thin CLI wrappers
=============================
Delegate each board entry point to the corresponding module in
``pw_probe_rs_target_utils``.

Board detector
--------------
.. literalinclude:: /targets/stm32_nucleo_f103/py/stm32_nucleo_f103_utils/device_detector.py
   :language: py
   :start-after: # the License.

Flasher
-------
.. literalinclude:: /targets/stm32_nucleo_f103/py/stm32_nucleo_f103_utils/flasher.py
   :language: py
   :start-after: # the License.

Unit test runner
----------------
The runner downloads the ELF image while halted, opens and flushes the serial
port, resets the target through ``probe-rs`` via ``on_port_ready`` so early
boot output is never lost, and parses the ``pw_unit_test`` output stream:

.. literalinclude:: /targets/stm32_nucleo_f103/py/stm32_nucleo_f103_utils/unit_test_runner.py
   :language: py
   :start-after: # the License.

Unit test server
----------------
The server discovers all attached boards and launches
``pw_target_runner_server`` with one worker entry per board. Outside Bazel,
``fallback_script`` allows the server to invoke ``unit_test_runner.py`` via
``sys.executable`` if the console script is not installed on ``PATH``:

.. literalinclude:: /targets/stm32_nucleo_f103/py/stm32_nucleo_f103_utils/unit_test_server.py
   :language: py
   :start-after: # the License.

Unit test client
----------------
.. literalinclude:: /targets/stm32_nucleo_f103/py/stm32_nucleo_f103_utils/unit_test_client.py
   :language: py
   :start-after: # the License.

Step 3: Wire Bazel and GN targets
=================================

Bazel Python targets
--------------------
``//targets/common/py`` exposes focused ``pw_py_library`` targets so each tool
only builds the dependencies it actually uses:

.. list-table::
   :header-rows: 1

   * - Target
     - Purpose
   * - ``//targets/common/py:config``
     - ``ProbeRsTargetConfig`` dataclass and package path extension.
   * - ``//targets/common/py:device_detector``
     - USB VCP discovery, sorting, macOS ``/dev/cu.*`` normalization, and
       deduplication.
   * - ``//targets/common/py:flasher``
     - ``probe-rs`` binary resolution (via ``:probe_rs_runfile`` on
       Linux/macOS), board selection, download, and reset.
   * - ``//targets/common/py:unit_test_runner``
     - Single-binary flash, reset, and serial ``pw_unit_test`` capture.
   * - ``//targets/common/py:unit_test_server``
     - Multi-board ``pw_target_runner_server`` configuration and launcher.
   * - ``//targets/common/py:unit_test_client``
     - ``pw_target_runner_client`` launcher (no ``probe-rs`` or server deps).
   * - ``//targets/common/py:pw_probe_rs_target_utils``
     - Umbrella library providing all of the above (useful for unit tests).

Wrap ``unit_test_runner`` in ``pw_py_importable_runfile`` so
``unit_test_server`` locates it hermetically under Bazel, and wrap
``_unit_test_client`` in ``platform_data`` targeting
``@bazel_tools//tools:host_platform`` so ``bazelisk test --config=<board>``
executes the client on the host:

.. literalinclude:: /targets/stm32_nucleo_f103/py/BUILD.bazel
   :language: bazel
   :start-after: # the License.
   :end-before: # Export files for documentation literalinclude examples.

Bazel flash macro
-----------------
Use ``flash_probe_rs_binary`` from :cs:`targets/common/flash.bzl` to create a
per-board flashing macro:

.. literalinclude:: /targets/stm32_nucleo_f103/flash.bzl
   :language: starlark
   :start-after: # the License.

You can then declare runnable flash targets alongside firmware binaries (or
call ``flash_probe_rs_binary`` directly with ``chip`` and ``extra_args``):

.. code-block:: bazel

   load("//targets/stm32_nucleo_f103:flash.bzl", "flash_stm32_nucleo_f103")

   flash_stm32_nucleo_f103(
       name = "flash_blinky",
       stm32_binary = ":blinky_stm32",
   )

GN Python package
-----------------
Define the board's ``pw_python_package`` depending on
``$dir_pigweed/targets/common/py``, register console scripts in ``setup.cfg``,
and add the package to ``pigweed_target_support_packages`` in
:cs:`pw_env_setup/BUILD.gn`:

.. literalinclude:: /targets/stm32_nucleo_f103/py/BUILD.gn
   :language: py
   :start-after: # the License.

.. literalinclude:: /targets/stm32_nucleo_f103/py/setup.cfg
   :language: ini
   :start-after: # the License.

Also add the board's host Python unit test target to ``all_host`` in
:cs:`workflows.json` so it runs in host presubmit builds.

Step 4: Share ``freertos_unit_test_main`` (optional)
====================================================
FreeRTOS targets using ``pw_sys_io`` for unit test output can alias
``//targets/common:freertos_unit_test_main`` instead of maintaining their own
test entry point:

.. code-block:: bazel

   # targets/<board>/BUILD.bazel
   alias(
       name = "unit_test_main",
       actual = "//targets/common:freertos_unit_test_main",
   )

.. code-block:: py

   # targets/<board>/BUILD.gn
   group("unit_test_main") {
     testonly = pw_unit_test_TESTONLY
     public_deps = [ "$dir_pigweed/targets/common:freertos_unit_test_main" ]
   }

The default test task stack size is ``1408`` words
(``PW_TARGETS_FREERTOS_UNIT_TEST_TASK_STACK_SIZE_WORDS``). Override it by
defining that macro in your target's module config target (wired via
``//pw_build:default_module_config`` /
``//targets/common:freertos_unit_test_main_config`` in Bazel, or
``pw_build_DEFAULT_MODULE_CONFIG`` /
``pw_targets_common_FREERTOS_UNIT_TEST_MAIN_CONFIG`` in GN).

-----------------
Running the tools
-----------------

Flashing a binary
=================
Flash with Bazel (uses hermetic ``probe-rs`` on Linux/macOS):

.. code-block:: console

   $ bazelisk run //targets/stm32_nucleo_f103/py:flash -- path/to/firmware.elf

Target a specific board by serial number, serial port, or explicit probe:

.. code-block:: console

   $ bazelisk run //targets/stm32_nucleo_f103/py:flash -- \
   > --stlink-serial 066DFF55 path/to/firmware.elf
   $ bazelisk run //targets/stm32_nucleo_f103/py:flash -- \
   > --probe 0483:374b:066DFF55 path/to/firmware.elf

Running on-device unit tests
============================
Start the unit test server once per attached board pool (Terminal 1):

.. code-block:: console

   $ bazelisk run //targets/stm32_nucleo_f103/py:unit_test_server

Then run any ``pw_cc_test`` on hardware (Terminal 2):

.. code-block:: console

   $ bazelisk test --config=stm32_nucleo_f103 //pw_status:status_test

Or run a single ELF binary directly without starting the server:

.. code-block:: console

   $ bazelisk run //targets/stm32_nucleo_f103/py:unit_test_runner -- \
   > --baud 115200 --test-timeout 15 path/to/status_test.elf

``probe-rs`` resolution order
=============================
``pw_probe_rs_target_utils.flasher.resolve_probe_rs()`` locates ``probe-rs`` in
the following order:

#. Bazel runfiles via ``//targets/common/py:probe_rs_runfile`` (Linux and
   macOS; fails with ``FileNotFoundError`` if the runfile module is present in
   an active Bazel runfiles environment but the binary is missing).
#. ``$PW_PROBE_RS_CIPD_INSTALL_DIR/bin/probe-rs`` (Pigweed bootstrap / CIPD
   environment).
#. ``probe-rs`` on ``PATH``.

On Windows, ``:probe_rs_runfile`` is omitted due to an upstream
``rules_probe_rs`` Windows label limitation, so Windows hosts resolve
``probe-rs`` from ``PW_PROBE_RS_CIPD_INSTALL_DIR`` or ``PATH``.
