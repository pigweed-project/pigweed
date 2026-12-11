.. _docs-category-observability:

=============
Observability
=============
Structured logging, tokenization, metrics, crash handling, and tracing for
resource-constrained devices. For how :ref:`module-pw_log` and
:ref:`module-pw_tokenizer` work with :ref:`module-pw_status`,
:ref:`module-pw_result`, and :ref:`module-pw_enum` to log custom statuses and
tokenized error messages, see :ref:`docs-error-handling`.

.. categories-start
.. +----------------------------------------------------------+
.. | WARNING: AUTO-GENERATED SECTION. DO NOT MANUALLY EDIT!   |
.. |                                                          |
.. | To regenerate this section, run:                         |
.. |   bazelisk run //docs/common/metadata:sync               |
.. |                                                          |
.. | Docs: https://pigweed.dev/contributing/docs/website.html |
.. +----------------------------------------------------------+

-------
Modules
-------
The following table lists all modules related to Observability.

.. csv-table::
   :header: "Name", "Status", "Description", "Languages"

   ":ref:`module-pw_log`", ":bdg-primary:`stable`", "Robust and portable logging for embedded projects", "C++, Java, Python, Rust"
   ":ref:`module-pw_tokenizer`", ":bdg-primary:`stable`", "Compress strings to shrink logs by +75%", "C, C++, Python, Rust, TypeScript, Java"
   ":ref:`module-pw_assert`", ":bdg-primary:`stable`", "Flexible crash triggering and handling", "C, C++, Rust"
   ":ref:`module-pw_console`", ":bdg-primary:`stable`", "Multi-purpose pluggable interactive console for dev & manufacturing", "Python"
   ":ref:`module-pw_cli_analytics`", ":bdg-primary:`stable`", "", ""
   ":ref:`module-pw_cpu_exception`", ":bdg-primary:`stable`", "", ""
   ":ref:`module-pw_format`", ":bdg-warning:`experimental`", "String formatting", "Rust"
   ":ref:`module-pw_hex_dump`", ":bdg-primary:`stable`", "Handy hexdump utilities", "C++"
   ":ref:`module-pw_metric`", ":bdg-primary:`stable`", "", ""
   ":ref:`module-pw_multisink`", ":bdg-primary:`stable`", "", ""
   ":ref:`module-pw_persistent_ram`", ":bdg-primary:`stable`", "Reliable memory across reboots for crash reporting", "C++"
   ":ref:`module-pw_snapshot`", ":bdg-primary:`stable`", "", ""
   ":ref:`module-pw_symbolizer`", ":bdg-primary:`stable`", "", ""
   ":ref:`module-pw_trace`", ":bdg-primary:`stable`", "", ""
   ":ref:`module-pw_web`", ":bdg-primary:`stable`", "", ""

.. Do not edit this toctree. To add non-module docs to this category,
.. create a separate toctree outside the categories-start /
.. categories-end block.
.. toctree::
   :maxdepth: 1
   :hidden:

   self
   Logging <../pw_log/docs>
   Tokenization <../pw_tokenizer/docs>
   Assertions <../pw_assert/docs>
   Console <../pw_console/docs>
   CLI analytics <../pw_cli_analytics/docs>
   CPU exceptions <../pw_cpu_exception/docs>
   String formatting <../pw_format/docs>
   Hex dump <../pw_hex_dump/docs>
   Metrics <../pw_metric/docs>
   Multisink <../pw_multisink/docs>
   Persistent RAM <../pw_persistent_ram/docs>
   Snapshots <../pw_snapshot/docs>
   Symbolizer <../pw_symbolizer/docs>
   Tracing <../pw_trace/docs>
   Web <../pw_web/docs>

.. +----------------------------------------------------------+
.. | END OF AUTO-GENERATED SECTION                            |
.. +----------------------------------------------------------+
.. categories-end

.. toctree::
   :maxdepth: 1
   :hidden:

   ../third_party/perfetto/docs
