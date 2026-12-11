.. _docs-category-core:

===========================
Data structures & utilities
===========================
Core building blocks for embedded C++, including exception-free
:ref:`error handling and tokenized status logs <docs-error-handling>`,
fixed-capacity containers, spans, strings, and callbacks.

.. grid:: 1

   .. grid-item-card:: :octicon:`shield-check` Error handling and tokenized status logs
      :link: docs-error-handling
      :link-type: ref
      :class-item: sales-pitch-cta-primary

      Use ``pw_enum``, ``pw_status``, ``pw_result``, ``pw_tokenizer``, and
      ``pw_log`` together for custom status types and 1-word tokenized error
      messages.

.. toctree::
   :maxdepth: 1
   :hidden:

   self
   Error handling <error_handling>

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
The following table lists all modules related to Data structures & utilities.

.. csv-table::
   :header: "Name", "Status", "Description", "Languages"

   ":ref:`module-pw_status`", ":bdg-primary:`stable`", "Exception-free error propagation for embedded", "C++, C, Python, Java, TypeScript, Rust"
   ":ref:`module-pw_result`", ":bdg-primary:`stable`", "Error propagation primitives: value-or-error", "C++"
   ":ref:`module-pw_containers`", ":bdg-primary:`stable`", "Generic collections of objects for embedded devices", "C++"
   ":ref:`module-pw_function`", ":bdg-primary:`stable`", "Embedded-friendly std::function", "C++"
   ":ref:`module-pw_enum`", ":bdg-secondary:`unstable`", "Rich enum support", "C++, Python"
   ":ref:`module-pw_numeric`", ":bdg-primary:`stable`", "Efficient mathematical utilities for embedded", "C++"
   ":ref:`module-pw_span`", ":bdg-primary:`stable`", "std::span for C++17", "C++"
   ":ref:`module-pw_string`", ":bdg-primary:`stable`", "Efficient, easy, and safe string manipulation", "C++"

.. Do not edit this toctree. To add non-module docs to this category,
.. create a separate toctree outside the categories-start /
.. categories-end block.
.. toctree::
   :maxdepth: 1
   :hidden:

   Status <../pw_status/docs>
   Result <../pw_result/docs>
   Containers <../pw_containers/docs>
   Functions <../pw_function/docs>
   Enums <../pw_enum/docs>
   Numeric <../pw_numeric/docs>
   Span <../pw_span/docs>
   Strings <../pw_string/docs>

.. +----------------------------------------------------------+
.. | END OF AUTO-GENERATED SECTION                            |
.. +----------------------------------------------------------+
.. categories-end
