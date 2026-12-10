.. _module-pw_numeric:

==========
pw_numeric
==========
.. pigweed-module::
   :name: pw_numeric

``pw_numeric`` is a collection of mathematical utilities optimized for embedded
systems.

**What belongs in this module?**

Any standalone mathematical, numerical, or statisitical utilities that are
optimized for embedded belong in ``pw_numeric``. This encompasses a broad area,
but since the C++ standard library provides many mathematical utilities already,
this module is not anticipated to be too large. If the module does grow
substantially, some features may be moved to other modules (e.g.
``pw_statistics``).

**What does NOT belong in this module?**

- Features available in the C++ standard library (``<cmath>``, ``<numeric>``,
  ``<bit>``, etc.) should not be duplicated.
- Pseudo-random number generation belongs in :ref:`module-pw_random`.
- Data integrity checking belongs in :ref:`module-pw_checksum`.
- Bit / byte manipulation belong in :ref:`module-pw_bytes`.

.. _module-pw_numeric-streaming-stats:

--------------------
Streaming statistics
--------------------
:cc:`pw::numeric::StreamingStats` computes the count, total, minimum, maximum,
average, and standard deviation of a stream of values without storing the
values. It uses constant memory and constant time per value, so it suits
measurements that arrive one at a time, such as the duration of each call to a
function.

.. code-block:: cpp

   #include "pw_numeric/streaming_stats.h"

   pw::numeric::StreamingStats<uint32_t> latency_us;

   latency_us.Add(120);
   latency_us.Add(180);

   // count() == 2, total() == 300, min() == 120, max() == 180,
   // average() == 150, stdev() == 30

Choose a value type that can hold the sum of all the values added, such as
``uint64_t`` for a long-running stream, or call ``Reset()`` periodically. Once
the sum overflows the value type, ``total()`` is wrong. So is ``average()`` if
the standard deviation is excluded, because the average is then the total
divided by the count. Use ``double`` for long streams of floating-point values,
because a ``float`` total stops growing once it is large.

The count, total, and average are always computed. The minimum, maximum, and
standard deviation are selected at compile time with
:cc:`pw::numeric::StreamingStatsConfig`. A statistic that is excluded adds no
work to ``Add()`` and no space to the object, and calling its accessor fails
to compile.

.. code-block:: cpp

   using pw::numeric::StreamingStatsConfig;

   // Track only the minimum and maximum.
   pw::numeric::StreamingStats<uint32_t,
                               StreamingStatsConfig::kMin |
                                   StreamingStatsConfig::kMax>
       latency_us;

To add one value that is measured in several parts, such as the time spent in
a function that is called several times per event, use ``AddPartial()`` to
accumulate the parts and ``SubmitPartial()`` to add their sum to the statistics
as one value. Like the optional statistics, this can be excluded: it is
``StreamingStatsConfig::kPartialValues``.

.. code-block:: cpp

   pw::numeric::StreamingStats<uint32_t> event_time_us;

   event_time_us.AddPartial(1);
   event_time_us.AddPartial(2);
   event_time_us.AddPartial(3);
   event_time_us.SubmitPartial();

   // count() == 1, total() == 6

``StreamingStats`` is not thread-safe. Guard it with a lock to add values in
one thread and read the statistics in another.

-----------------
C++ API reference
-----------------
Moved: :cc:`pw_numeric`
