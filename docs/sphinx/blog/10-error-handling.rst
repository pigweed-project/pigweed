.. _blog-10-error-handling:

========================================================================
Pigweed Blog #10: Rich error handling in 32 bits with zero flash strings
========================================================================
*Published on 2026-12-04 by Wyatt Hepler, Maya Hegde, and Keir Mierle*

Every embedded engineer has stared at a field log like this at 2 AM:

.. code-block:: none

   ERR Sensor init failed: INTERNAL

Which check failed? Did the I2C bus NACK, did a clock stretch time out, or was
the calibration sector corrupt? On a server, you would attach a message to
``absl::Status`` and move on. On a microcontroller with no heap, no C++
exceptions, and a tight flash budget, teams usually pick between two bad
options:

* Return bare integers or overloaded generic codes and guess what failed in
  production.
* Put a ``PW_LOG_ERROR`` right before every ``return``, bloating call sites and
  flooding logs with duplicates as an error unwinds up the call stack.

Over the last several months, we shipped upgrades across five Pigweed modules
(:ref:`module-pw_enum`, :ref:`module-pw_status`, :ref:`module-pw_result`,
:ref:`module-pw_tokenizer`, and :ref:`module-pw_log`) so you no longer have to
make that tradeoff. You can define domain-specific status types, return them
with :cc:`pw::Result`, attach compile-time error messages, and log the result
in a single call:

.. code-block:: none

   ERR Temp sample failed: CRC_MISMATCH (Frame CRC-8 mismatch)

When tokenized status messages are enabled, **the status code and its error
message share a single 32-bit word with zero strings stored in flash**. When
disabled, the messages compile out completely.

--------------------------------
Attach once, propagate, log once
--------------------------------
Instead of logging at every failure branch, you attach a short compile-time
message where the failure happens, unwind through :cc:`pw::Result` and
:cc:`PW_TRY_ASSIGN`, and log once at the handling boundary with
:cc:`PW_LOG_STATUS`:

.. code-block:: c++

   using sensor_demo::SensorStatus;

   pw::Result<int32_t, SensorStatus> ReadTemperatureMilliC() {
     if (!VerifyCrc()) {
       return SensorStatus::CrcMismatch(PW_STATUS_MSG("Frame CRC-8 mismatch"));
     }
     return 24850;
   }

   pw::Result<int32_t, SensorStatus> ReadAverageTempMilliC() {
     PW_TRY_ASSIGN(const int32_t first, ReadTemperatureMilliC());
     PW_TRY_ASSIGN(const int32_t second, ReadTemperatureMilliC());
     return (first + second) / 2;
   }

   void SampleTemperature() {
     pw::Result<int32_t, SensorStatus> temp = ReadAverageTempMilliC();
     if (!temp.ok()) {
       PW_LOG_ERROR("Temp sample failed: " SENSOR_DEMO_SENSOR_STATUS_FMT,
                    PW_LOG_STATUS(temp));
     }
   }

Key features:

* **Incremental adoption:** You do not need custom enums to start. Add
  :cc:`PW_STATUS_MSG` to existing :cc:`pw::Status` calls. Messages default to
  off with zero size overhead, and ``==`` compares only the status code, so
  enabling messages does not change control flow or break unit tests. See the
  :ref:`quickstart <docs-error-handling-quickstart>`.
* **Domain-specific statuses shared across C++ and Python:** When generic codes
  cannot express driver failures such as I2C NACK vs. timeout, use
  :ref:`module-pw_enum` to define domain-specific status types in C++ headers or
  in a single TOML/JSON schema. From one schema, you generate matching C++
  firmware types, Python ``IntEnum`` classes for host tools, and versioned
  tokenizer domains. See :ref:`docs-error-handling-custom-status`.
* **Compiler-enforced layer boundaries:** :cc:`pw::Result` accepts any
  :cc:`pw::StatusBase` subclass (``pw::Result<T, SensorStatus>``) and preserves
  attached messages through :cc:`PW_TRY_ASSIGN` and monadic chaining. Because
  distinct status types do not implicitly convert, trying to forward a low-level
  ``I2cStatus`` out of a ``SensorStatus`` API fails at compile time instead of
  silently leaking bus errors upward. See :ref:`docs-error-handling-layering`.
* **One log call across host and MCU:** The same :cc:`PW_LOG_STATUS` call prints
  readable strings on plaintext host builds, emits a single 32-bit word with
  zero flash strings on tokenized MCU builds, or logs just the status code in
  minimal builds. Compile-time checks catch mismatches between your status and
  log configurations. See :ref:`docs-error-handling-logging`.

-----------------------------------------------------------
How a status code and error message fit in a single 32 bits
-----------------------------------------------------------
Packing both a typed status and an optional error message into one ``uint32_t``
without storing strings in flash works because every piece of metadata is known
at compile time:

1. **Exact bit widths:** :ref:`module-pw_enum` computes the exact number of bits
   each status enum needs (for example, 5 bits for :cc:`pw::Status` or 3 bits
   for a 5-value ``SensorStatus``), leaving 27 to 29 bits free in one 32-bit
   word.
2. **Compile-time masked hashing:** :cc:`PW_STATUS_MSG` hashes the message
   string into those upper bits and writes the string mapping only to the ELF
   token database, never to device flash. Creating
   ``pw::Status::NotFound(PW_STATUS_MSG("No such key"))`` compiles down to
   loading a single 32-bit constant: ``0xf260ec85``.
3. **In-place bit-field detokenization:** :cc:`PW_LOG_STATUS` logs that single
   word using :ref:`bit-field nested tokens
   <module-pw_tokenizer-bit-field-tokens>`. Off-device, the detokenizer masks
   the low bits to look up the status code and the high bits to look up the
   message, then concatenates them:

.. code-block:: none

   32-bit status word: 0xf260ec85

   Bits 31                      5   4         0
        +------------------------+-------------+
        |  Message token (27 b)  |  Code (5 b) |
        |  0xf260ec80            |  0x05       |
        +------------------------+-------------+

   Off-device detokenizer lookup:
     1. Low 5 bits   (0x00000005) in ::pw::Status          -> "NOT_FOUND"
     2. High 27 bits (0xf260ec80) in ::pw::Status::Message -> " (No such key)"
     Result: "NOT_FOUND (No such key)"

Put simply, **the firmware never formats a string or touches flash; it loads one
32-bit constant, hands it to the logger, and lets the host split the bits back
into two strings**.

You control how status messages are stored at build time by selecting one of
three modes: **disabled** (messages compile out completely), **tokenized**
(code and message token share one 32-bit word with no strings in flash), or
**string** (plaintext string pointers, typically for host tests). In every mode,
each log call passes a single argument to :ref:`module-pw_log`:

.. list-table::
   :header-rows: 1
   :widths: 18 28 24 30

   * - Build mode
     - Status object size
     - Flash string cost
     - Log output
   * - Disabled (default)
     - 1 to 4 bytes (enum code only)
     - 0 bytes
     - ``CRC_MISMATCH``
   * - Tokenized (MCU)
     - 4 bytes (code + token in one ``uint32_t``)
     - 0 bytes (stored in ELF token database)
     - ``CRC_MISMATCH (Frame CRC-8 mismatch)``
   * - String (host)
     - 8 bytes on 32-bit, 16 bytes on 64-bit (code + string pointer)
     - Full message strings in binary
     - ``CRC_MISMATCH (Frame CRC-8 mismatch)``

For the full bit-packing mechanics and per-module memory tradeoffs, see
:ref:`docs-error-handling-under-the-hood` and :ref:`docs-error-handling-size`.

----------------------------
What's ready and what's next
----------------------------
The full C++ workflow (including Bazel, GN, and CMake integration) works today,
with off-device bit-field detokenization supported in both Python and Rust.
Planned follow-up work includes cross-domain message forwarding (so messages can
cross status-type boundaries without logging first), bit-field detokenization in
C++, TypeScript, and Java, and bringing ``pw_enum`` code generation and
bit-packed status messages to Rust. See :ref:`docs-error-handling-limitations`
for details.

-----------
Get started
-----------
See :ref:`docs-error-handling` for build setup instructions, complete compiled
C++ and Python examples, and API guidelines.
