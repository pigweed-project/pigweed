.. _module-pw_atomic:

=========
pw_atomic
=========
.. pigweed-module::
   :name: pw_atomic

``pw_atomic`` provides software implementations of atomic memory operations.

The module exposes build targets which implement the atomic function API
expected by ``stdatomic.h`` for specific architecture targets. These libraries
are not intended to be directly depended on by other modules, but instead linked
into the final application images compiled by the build.

---------------------------
atomic_cortex_m_single_core
---------------------------
``atomic_cortex_m_single_core`` provides compiler-runtime ``__atomic_*``
helpers implemented with local ``PRIMASK`` interrupt masking and full-system
``dmb sy`` barriers (``atomic_cortex_m`` remains temporarily as a deprecated
alias while downstream consumers migrate):

- **ARMv6-M (Cortex-M0 / M0+)**: Provides 1-, 2-, 4-, and 8-byte plus generic
  ``__atomic_*`` helpers, because ARMv6-M lacks hardware ``LDREX``/``STREX``
  exclusive instructions.
- **ARMv7-M, ARMv7E-M, and ARMv8-M (Cortex-M3 / M4 / M7 / M23 / M33 / M55 /
  M85)**: Compilers lower 1-, 2-, and 4-byte atomics inline using hardware
  ``LDREX``/``STREX`` instructions, so ``atomic_cortex_m_single_core`` is not
  needed for 32-bit or narrower atomics. Because these architectures still lack
  64-bit hardware exclusive instructions (``LDREXD``/``STREXD``),
  ``atomic_cortex_m_single_core`` provides 8-byte and generic ``__atomic_*``
  helpers for single-core targets.

.. warning::

   ``atomic_cortex_m_single_core`` is **uniprocessor (single-core) only** and is
   **not safe on multi-core (SMP) systems** (such as dual-core RP2040/RP2350
   applications running on both cores). Raising ``PRIMASK`` only masks
   interrupts on the local core and cannot synchronize concurrent accesses from
   another core.

   For SMP systems, use an SMP-safe platform or toolchain atomic runtime (such
   as ``pico_atomic`` from ``pico-sdk``), or follow
   :ref:`docs-embedded-cpp-atomics` by keeping atomics 32-bit or narrower on
   ARMv7-M/v8-M or guarding wider state with a cross-core lock such as
   :cc:`pw::sync::InterruptSpinLock`.

To prevent accidental use on multi-core targets,
``atomic_cortex_m_single_core`` requires explicit single-core opt-in:

- **GN**: Define ``PW_ATOMIC_CONFIG_SMP=0`` via ``pw_atomic_CONFIG`` (or
  ``pw_build_DEFAULT_MODULE_CONFIG``) and link
  ``$dir_pw_atomic:atomic_cortex_m_single_core``.
- **Bazel**: Add ``@pigweed//pw_atomic:uniprocessor_compatible`` to the
  platform's ``constraint_values`` (and optionally set ``PW_ATOMIC_CONFIG_SMP``
  via ``@pigweed//pw_atomic:config_override``), then link
  ``@pigweed//pw_atomic:atomic_cortex_m_single_core``.
- **CMake**: Define ``PW_ATOMIC_CONFIG_SMP=0`` via ``pw_atomic_CONFIG`` and link
  ``pw_atomic.atomic_cortex_m_single_core``.
