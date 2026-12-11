.. _module-pw_status:

=========
pw_status
=========
.. pigweed-module::
   :name: pw_status

   - **Easy**: Simple to understand, includes convenient macro
     :cc:`PW_TRY`
   - **Efficient**: No memory allocation, no exceptions
   - **Established**: Just like ``absl::Status``, deployed extensively at Google
   - **Customizable**: Create custom status types for domain-specific error
     codes with :ref:`pw_enum <module-pw_status-guide-custom-status>`

   :cc:`pw::Status` is Pigweed's error propagation primitive, enabling
   exception-free error handling. The primary feature of ``pw_status`` is the
   :cc:`pw::Status` class, a simple, zero-overhead status object that
   wraps a status code, and the ``PW_TRY`` macro. For example:

   .. code-block:: cpp

      #include "pw_log/log.h"
      #include "pw_log/status.h"
      #include "pw_status/status.h"

      pw::Status ImuEnable() {
        if (!device_has_imu) {
          return Status::FailedPrecondition();
        }
        PW_TRY(ImuSpiSendEnable());  // Propagates failure on non-OK status.
        return pw::OkStatus();
      }

      void Initialize() {
        if (auto status = ImuEnable(); status.ok()) {
          PW_LOG_INFO("Imu initialized successfully");
        } else {
          if (status.IsFailedPrecondition()) {
            PW_LOG_WARN("No IMU present");
          } else {
            // Logs the status by name, e.g. "IMU init failed: UNAVAILABLE".
            PW_LOG_ERROR("IMU init failed: " PW_STATUS_FMT, PW_LOG_STATUS(status));
          }
        }
      }

``pw_status`` provides an implementation of status in every supported
Pigweed language, including C, Rust, TypeScript, Java, and Python.

Pigweed's status matches Google's standard status codes (see the `Google APIs
repository
<https://github.com/googleapis/googleapis/blob/HEAD/google/rpc/code.proto>`_).
These codes are used extensively in Google projects including `Abseil
<https://abseil.io>`_ (`status/status.h
<https://cs.opensource.google/abseil/abseil-cpp/+/HEAD:absl/status/status.h>`_)
and `gRPC <https://grpc.io>`_ (`doc/statuscodes.md
<https://github.com/grpc/grpc/blob/HEAD/doc/statuscodes.md>`_).

For an end-to-end guide showing how ``pw_status`` works together with
:ref:`module-pw_enum`, :ref:`module-pw_result`, :ref:`module-pw_tokenizer`, and
:ref:`module-pw_log`, see :ref:`docs-error-handling`.

.. grid:: 2

   .. grid-item-card:: :octicon:`rocket` Get Started & Guides
      :link: module-pw_status-get-started
      :link-type: ref
      :class-item: sales-pitch-cta-primary

      Integrate pw_status into your project, see common uses

   .. grid-item-card:: :octicon:`code-square` API Reference
      :link: module-pw_status-reference
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      Detailed description of pw_status's methods.

.. _module-pw_status-quickref:

---------------
Quick reference
---------------
See :ref:`module-pw_status-codes` for the precise semantics of each error, as
well as how to spell the status in each of our supported languages.  Click on
the status names below to jump directly to that error's reference.

.. list-table::
   :widths: 35 5 60
   :header-rows: 1

   * - Status
     - Code
     - Description
   * - :c:enumerator:`OK`
     - 0
     - Operation succeeded
   * - :c:enumerator:`CANCELLED`
     - 1
     - Operation was cancelled, typically by the caller
   * - :c:enumerator:`UNKNOWN`
     - 2
     - Unknown error occurred. Avoid this code when possible.
   * - :c:enumerator:`INVALID_ARGUMENT`
     - 3
     - Argument was malformed; e.g. invalid characters when parsing integer
   * - :c:enumerator:`DEADLINE_EXCEEDED`
     - 4
     - Deadline passed before operation completed
   * - :c:enumerator:`NOT_FOUND`
     - 5
     - The entity that the caller requested (e.g. file or directory) is not
       found
   * - :c:enumerator:`ALREADY_EXISTS`
     - 6
     - The entity that the caller requested to create is already present
   * - :c:enumerator:`PERMISSION_DENIED`
     - 7
     - Caller lacks permission to execute action
   * - :c:enumerator:`RESOURCE_EXHAUSTED`
     - 8
     - Insufficient resources to complete operation; e.g. supplied buffer is too
       small
   * - :c:enumerator:`FAILED_PRECONDITION`
     - 9
     - System isn't in the required state; e.g. deleting a non-empty directory
   * - :c:enumerator:`ABORTED`
     - 10
     - Operation aborted due to e.g. concurrency issue or failed transaction
   * - :c:enumerator:`OUT_OF_RANGE`
     - 11
     - Operation attempted out of range; e.g. seeking past end of file
   * - :c:enumerator:`UNIMPLEMENTED`
     - 12
     - Operation isn't implemented or supported
   * - :c:enumerator:`INTERNAL`
     - 13
     - Internal error occurred; e.g. system invariants were violated
   * - :c:enumerator:`UNAVAILABLE`
     - 14
     - Requested operation can't finish now, but may at a later time
   * - :c:enumerator:`DATA_LOSS`
     - 15
     - Unrecoverable data loss occurred while completing the requested operation
   * - :c:enumerator:`UNAUTHENTICATED`
     - 16
     - Caller does not have valid authentication credentials for the operation

.. _module-pw_status-logging:

----------------
Logging statuses
----------------
To log a status, describe what failed, then log the status with
:cc:`PW_STATUS_FMT` and :cc:`PW_LOG_STATUS` from ``pw_log/status.h``
(``//pw_log:status``):

.. literalinclude:: ../pw_log/log_status_test.cc
   :language: cpp
   :start-after: [pw_log-status-example]
   :end-before: [pw_log-status-example]

The status is logged by name. If it has a :ref:`message
<module-pw_status-messages>`, the message follows in parentheses:

.. code-block:: output

   Read failed: OUT_OF_RANGE
   Read failed: INVALID_ARGUMENT (Sector cannot be negative)

Messages are only logged if the project :ref:`enables them
<module-pw_status-messages-config>`. Otherwise, the second line is
``Read failed: INVALID_ARGUMENT``.

- **Write logs as** ``"<what failed>: " PW_STATUS_FMT``. The status needs no
  other punctuation. The parentheses show where a message ends, so the status
  can also be followed by more text.
- **Results**: ``PW_LOG_STATUS`` also accepts a :cc:`pw::Result` or
  :cc:`pw::StatusWithSize`. Pass the object itself
  (``PW_LOG_STATUS(result)``).
- **Custom statuses**: Statuses generated by ``pw_enum`` have their own format
  macro to use in place of ``PW_STATUS_FMT``, such as
  ``MY_DRIVER_I2C_STATUS_FMT``. See :ref:`logging pw_enum statuses
  <module-pw_enum-status-logging>`.
- **Code only**: To log the code and never the message, use
  :cc:`PW_STATUS_CODE_FMT` with :cc:`PW_LOG_ENUM`.
- **Tokenized logs**: With a tokenizing ``pw_log`` backend, the status code and
  message are logged as tokens instead of strings. See :ref:`PW_LOG_STATUS
  details <module-pw_log-tokenized-args-status>`.

.. _module-pw_status-status-base:

-----------------------------------
Custom status codes with StatusBase
-----------------------------------
:cc:`pw::StatusBase` is a base class template that provides Pigweed status
semantics for custom code types, such as domain-specific error enums or integer
codes. It provides ``ok()`` checks, ``[[nodiscard]]`` enforcement, and error
propagation with :cc:`PW_TRY` and :cc:`pw::Result`. Pigweed's standard
:cc:`pw::Status` is itself implemented as a concrete class inheriting from
``StatusBase<Status, PW_STATUS_OK>``.

Each ``StatusBase`` specialization designates one code value as success (``ok()
== true``). Custom status types are constructed from a status code (e.g.
``MyStatus(MyStatus::Code::kFailed)``). They default construct to the OK code.
The underlying code type is aliased as ``MyStatus::Code``.

Enum status codes
=================
Enums are recommended for custom status codes because they prevent arbitrary or
unknown values and allow the compiler to warn about unhandled cases in
``switch`` statements.

The recommended way to define an enum-based status type is with
:ref:`module-pw_enum`'s :cc:`PW_ENUM_STATUS` macro (see
:ref:`module-pw_status-guide-custom-status`). ``PW_ENUM_STATUS`` generates a
``StatusBase``-derived class from an enum, complete with a factory function for
each error code, ``Is*()`` query functions, stringification, and tokenized
logging support.

If not using ``pw_enum``, :cc:`pw::StatusOf` (:ref:`guide
<module-pw_status-guide-custom-status-of>`) is a ``final``, ``[[nodiscard]]``
status class template that wraps an existing enum:

.. literalinclude:: status_base_test.cc
   :language: cpp
   :start-after: [pw_status-status_base-custom_enum]
   :end-before: [pw_status-status_base-custom_enum]

Callers inspect the status or compare it directly against the underlying enum:

.. literalinclude:: status_base_test.cc
   :language: cpp
   :dedent:
   :start-after: [pw_status-status_base-caller]
   :end-before: [pw_status-status_base-caller]

To fully customize the status class, :ref:`subclass StatusBase directly
<module-pw_status-guide-custom-status-manual>`.

Non-enum status codes
=====================
Enums are recommended for status codes because they prevent arbitrary or unknown
values and allow the compiler to warn about unhandled cases in ``switch``
statements. However, ``StatusBase`` also supports non-enum types such as
integers when interfacing with existing protocols or numeric error codes. For
example, HTTP status codes can be represented with ``200`` designating success:

.. literalinclude:: status_base_test.cc
   :language: cpp
   :start-after: [pw_status-status_base-non_enum]
   :end-before: [pw_status-status_base-non_enum]

Callers handle non-enum statuses in the same way:

.. literalinclude:: status_base_test.cc
   :language: cpp
   :dedent:
   :start-after: [pw_status-status_base-non_enum_caller]
   :end-before: [pw_status-status_base-non_enum_caller]

.. _module-pw_status-messages:

Status messages
===============
:cc:`pw::Status` and other ``StatusBase``-derived statuses can carry an
optional error message alongside their status code. Messages add context to an
error without adding codes (e.g. *which* argument was invalid).

To attach a message, include ``pw_status/message.h`` (``//pw_status:message``)
and pass a :cc:`PW_STATUS_MSG` to a factory function or constructor:

.. literalinclude:: status_base_test.cc
   :language: cpp
   :start-after: [pw_status-status_base-message]
   :end-before: [pw_status-status_base-message]

When the status is :ref:`logged <module-pw_status-logging>`, its message
follows its code in parentheses:

.. code-block:: output

   Read failed: INVALID_ARGUMENT (Sector cannot be negative)

- Write messages as short phrases without a period at the end. Say what the
  status code cannot, rather than repeating it.
- ``PW_STATUS_MSG`` only accepts string literals.
- Messages are only stored for non-OK statuses.
- ``has_message()`` reports whether a status has a message. ``message()``
  returns the message, which can be passed to another status of the same type
  to change the code and keep the message.
- A message with no text (``PW_STATUS_MSG("")``) is still a message. It logs as
  ``CODE ()``.
- Unlike ``absl::Status``, equality comparisons (``==`` and ``!=``) consider
  only the status code and ignore messages, so attaching a message or changing
  :cc:`PW_STATUS_CFG_MESSAGES` never changes comparison results.
- ``Update()``, :cc:`PW_TRY`, and :cc:`pw::Result` carry the message along with
  the code. :cc:`pw::StatusWithSize` does not have room for a message.
- Creating a status with a message is ``constexpr`` in C++23 and later, and is
  never ``constexpr`` in earlier standards.
- Messages are local to the process (for logging) and are not serialized by
  :ref:`module-pw_rpc`. To send error details over RPC, encode them in the
  response protobuf; see :ref:`pw_rpc2 error reporting
  <module-pw_rpc2-error-reporting>` and :ref:`pw_rpc error reporting
  <module-pw_rpc-error-reporting>`.

Which statuses support messages
-------------------------------
A status type supports messages if its code is an enum registered with
:cc:`PW_ENUM` whose values are all from 0 to 65535. This includes
:cc:`pw::Status` and most statuses generated by :cc:`PW_ENUM_STATUS`.

Passing a ``PW_STATUS_MSG`` to any other status type is a compile error,
whether or not messages are enabled. This applies to statuses with integer
codes, with enums that are not registered with ``PW_ENUM``, and with enums that
have negative or larger values. It also applies to status types that opt out of
messages, such as those that represent a state rather than an error:

.. code-block:: cpp

   using CompactStatus = pw::StatusOf<Code::kOk, pw::StatusMessages::kDisabled>;

.. _module-pw_status-messages-config:

Enabling messages
-----------------
Messages are disabled by default. ``PW_STATUS_MSG`` arguments are then
discarded at compile time, and every status is exactly as large as its code, so
messages can be added to code freely.

Set the :cc:`PW_STATUS_CFG_MESSAGES` module configuration option to store
messages. Messages are stored in the form the :ref:`pw_log <module-pw_log>`
backend emits, so choose the value that matches the backend:

- :cc:`PW_STATUS_CFG_MESSAGES_TOKENIZED`, for backends that tokenize logs
  (e.g. ``pw_log_tokenized``): The string is tokenized with
  :ref:`module-pw_tokenizer`. The status is one 32-bit word: the code in
  as many low bits as the enum's values need (5 for ``pw::Status``), and the
  message's token in the rest. Checking ``ok()`` is unchanged and reading the
  code costs one mask. The word is logged as is, as a
  :ref:`bit field token <module-pw_tokenizer-bit-field-tokens>`.

  Each status code enum has its own token domain for messages, since message
  tokens are masked to fit the bits its code leaves free. The domain is the
  code enum's domain followed by ``::Message`` (:cc:`PW_STATUS_MSG_DOMAIN`),
  such as ``::pw::Status::Message``.
- :cc:`PW_STATUS_CFG_MESSAGES_STRING`, for other backends: A pointer to the
  string literal is stored next to the code, so a status is two words.

``pw_status`` cannot see the ``pw_log`` backend, so it cannot choose for you.
``pw_log/status.h`` fails to compile if the option does not match the backend.

- **Bazel**: Set ``--@pigweed//pw_status:messages=tokenized`` or
  ``--@pigweed//pw_status:messages=string``, for example in the flags of each
  platform.
- **GN** and **CMake**: Define ``PW_STATUS_CFG_MESSAGES`` in
  ``pw_status_CONFIG``, e.g.
  ``PW_STATUS_CFG_MESSAGES=PW_STATUS_CFG_MESSAGES_TOKENIZED``.

.. warning::

   Status codes must be valid enumerators. They are not range checked, and
   with tokenized messages, a value that needs more bits than the enum's values
   do corrupts both the code and the message. Check integers from outside the
   program before casting them to a status code, e.g. with
   :cc:`pw::StatusFromCodeOrUnknown` or :cc:`pw::IsValidEnum`.

Should I use a custom status?
=============================
Custom status types offer significant advantages, but are not a fit for every
scenario or project.

**Advantages**

* **Resolve ambiguity**: Each distinct error can map to its own code. No more
  wondering which resource was exhausted for :c:enumerator:`RESOURCE_EXHAUSTED`.
* **Better API contracts for callers**: APIs only produce codes that make sense.
  Callers do not have consider codes that will never be returned.
* **Better API contracts for implementers**: API implementers are constrained to
  defined codes and cannot return codes that do not apply. No need to check that
  an implementation returned a supported code.
* **Thoughtful layering of status domains**: Prevent users from mindlessly
  forwarding errors between API layers with :cc:`PW_TRY`, which loses meaning
  and specificity.

**Disadvantages**

* **Cognitive load**: Users have to learn different status codes for different
  APIs.
* **Enum proliferation**: Custom statuses could lead to a proliferation of
  enums, even when fewer status types would be better.

Whether and how to use custom status types is ultimately a project decision.

.. toctree::
   :hidden:
   :maxdepth: 1

   guide
   reference
