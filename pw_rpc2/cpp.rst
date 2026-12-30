.. _module-pw_rpc2-cpp:

=====================
C++ client and server
=====================
.. pigweed-module-subpage::
   :name: pw_rpc2

.. note::

   This page is incomplete and under active development.

.. _module-pw_rpc2-cpp-connections:

-----------------------
Connections and sockets
-----------------------
:cc:`pw::rpc2::Client` and :cc:`pw::rpc2::Server` communicate over
:cc:`pw::transport::ReliableSocket` connections. Each socket is a private
communication channel between one client and one server and **cannot be
shared**. Once a socket is passed to :cc:`pw::rpc2::Client::Connect()
<pw::rpc2::Client::Connect>` or accepted by a :cc:`pw::rpc2::Server` listener,
that endpoint owns all reads and writes on the socket.

* **Sharing one client connection across callers:** Copy the
  :cc:`pw::rpc2::Client` handle (or generated service clients wrapping it). All
  copies multiplex their RPC calls over the same client-server connection.
* **Running multiple RPC clients over one socket:** Add a connection
  multiplexing layer on top of the underlying socket that exposes an independent
  :cc:`ReliableSocket <pw::transport::ReliableSocket>` (via a
  :cc:`ReliableConnector <pw::transport::ReliableConnector>` and
  :cc:`ReliableListener <pw::transport::ReliableListener>`) for each client.

.. _module-pw_rpc2-cpp-errors:

--------------
Error handling
--------------
``pw_rpc2`` APIs report framework-level errors as a :cc:`pw::rpc2::RpcStatus`,
or as a :cc:`pw::rpc2::RpcResult<T> <pw::rpc2::RpcResult>` that holds either a
value or an :cc:`RpcStatus <pw::rpc2::RpcStatus>`. For application-level domain
errors, see :ref:`module-pw_rpc2-error-reporting`. An :cc:`RpcStatus
<pw::rpc2::RpcStatus>` is a single :cc:`pw::rpc2::RpcCode`. Each code maps to
one distinct action, so the code alone tells the caller what to do next. Check
for a specific code with its ``Is*()`` function, such as
``status.IsEndOfStream()``.

A status does not say exactly what went wrong. ``pw_rpc2`` logs the precise
cause where it detects an error, including the precise error code when the peer
ended a call (see :ref:`module-pw_rpc2-protocol-error-codes`). The exceptions
are a closed connection, which is the most common cause of ``kDisconnected``,
and errors whose code already says what happened, such as ``kEndOfStream``,
``kClosed``, and ``kWriteClosed``. Use the code to decide how to respond, and
the logs to debug.

``pw_rpc2`` logs under the module name ``RPC2`` at a configurable level,
:cc:`PW_RPC2_LOG_LEVEL`. Set it through
``@pigweed//pw_rpc2/cpp:config_override``.

.. list-table::
   :header-rows: 1
   :widths: 20 40 40

   * - Code
     - Meaning
     - What to do next
   * - ``kOk``
     - Success.
     - Continue.
   * - ``kEndOfStream``
     - The peer finished its stream and every message has been read. Not a
       failure. For a client, the RPC finished successfully.
     - Stop reading.
   * - ``kCancelled``
     - Application code on either side ended the call, explicitly or
       implicitly, such as by dropping a call handle.
     - Stop work on the call. Don't retry automatically; application logic
       chose to end it.
   * - ``kClosed``
     - You closed the :cc:`Client <pw::rpc2::Client>` or :cc:`Server
       <pw::rpc2::Server>`, or the object you used is empty.
     - Up to you; you closed this call.
   * - ``kWriteClosed``
     - The call's outbound direction is closed. The call itself may still be
       open.
     - Stop writing. If a response or more messages are expected, keep reading.
   * - ``kDisconnected``
     - The connection is gone or couldn't be made, for a reason that a new
       connection can fix. Whether the peer processed in-flight calls is
       unknown.
     - Create a new :cc:`Client <pw::rpc2::Client>`, with backoff. Retry
       in-flight calls only if they're idempotent. On a server, stop work on
       the call.
   * - ``kResourceExhausted``
     - This endpoint couldn't allocate memory for the operation. The peer
       wasn't involved.
     - Free local resources (finish or drop other calls, or run fewer at once),
       then retry. Backing off against the server won't help.
   * - ``kUnavailable``
     - The server couldn't take the call right now. The method never ran.
     - Retry later with backoff. Retrying is safe even for methods that aren't
       idempotent.
   * - ``kAborted``
     - The server started the call, then ended it for a reason outside the
       method's control. The method may have partly run.
     - Retry only if the method is idempotent; otherwise, report the failure.
   * - ``kUnimplemented``
     - The server doesn't offer this method in the form the client expects.
     - Don't retry against this server. Fall back (for example, to an older API
       or a feature-detected path), or fix the deployment or schema mismatch.
   * - ``kMessageTooLarge``
     - An outbound message is larger than the transport or reservation allows.
       Nothing was sent, and the call is still open.
     - Send a smaller message (for example, split it to fit within
       ``max_write_size_bytes()``), or raise the reservation or transport limit.
   * - ``kDataError``
     - A message couldn't be encoded or decoded. After a local write, nothing
       was sent and the call is still open. After a local read, that message is
       dropped, but a stream stays open and the next read may succeed. If the
       server couldn't decode the request, the call is over.
     - Don't resend the same message unchanged; fix it or the schema mismatch.
   * - ``kProtocolError``
     - An endpoint broke the protocol, the endpoints' protocol versions are
       incompatible, or an RPC implementation has a bug. If the error closed
       the connection, later calls on the same :cc:`Client <pw::rpc2::Client>`
       also report ``kProtocolError``.
     - Nothing fixes it at runtime: reconnecting and retrying won't help. Log
       or report it; it needs a code or deployment fix.
   * - ``kDeadlineExceeded``
     - A timeout expired before the operation completed. Unary calls cancel the
       call (the method may have partly run); a stream start timeout leaves the
       call unstarted; a read, write, or client-stream response timeout gives up
       only that operation and leaves the call open.
     - Retry unary calls only if idempotent, or call ``Read()``, ``Write()``, or
       ``ReadResponse()`` again (or cancel the call) on a stream, possibly with
       a longer timeout.

Codes that look similar call for different responses:

* ``kCancelled`` versus ``kAborted``: application code ended the call (don't
  retry automatically), or a server condition ended it after the method
  started (retry if idempotent).
* ``kClosed`` versus ``kDisconnected``: you closed it (nothing to do), or it
  went away on its own (reconnect).
* ``kClosed`` versus ``kWriteClosed``: the whole object is unusable, or only
  writing is over (keep reading).
* ``kResourceExhausted`` versus ``kUnavailable``: free local memory, or back
  off from the server.
* ``kUnavailable`` versus ``kAborted``: retrying is always safe, or only if
  the method is idempotent.
* ``kUnimplemented`` versus ``kProtocolError``: fall back to another method,
  or report a bug.
* ``kMessageTooLarge`` versus ``kDataError``: shrink the message, or fix its
  content or schema.
* ``kDisconnected`` versus ``kProtocolError``: reconnecting helps, or it
  doesn't.

Client timeouts
===============
A unary call waits as long as it takes for the server to respond. To bound the
wait, pass a timeout when making the call. If the timeout expires first, the
call is cancelled and the future resolves to ``kDeadlineExceeded``. The
future's value type does not change.

.. code-block:: c++

   constexpr auto kTimeout =
       pw::chrono::SystemClock::for_at_least(std::chrono::seconds(5));

   // Generated pwpb client:
   auto response = co_await echo_client.Echo({.msg = "hi"}, kTimeout);
   if (response.status().IsDeadlineExceeded()) {
     // Timed out; the call was cancelled.
   } else if (response.ok()) {
     Use(*response);
   }

   // Raw client (already-encoded bytes):
   auto raw_response = co_await raw_echo_client.Echo::Copy(
       pw::ConstBuf::Unowned(request_bytes), kTimeout);

The timeout is measured with :cc:`pw::chrono::SystemClock` by default.
Generated unary overloads and ``Method::Copy()`` accept a
:cc:`pw::async2::TimeProvider<pw::chrono::SystemClock>&
<pw::async2::TimeProvider>` as the last argument to substitute another
``SystemClock`` provider, such as
:cc:`pw::async2::SimulatedTimeProvider<pw::chrono::SystemClock>
<pw::async2::SimulatedTimeProvider>` in tests.

A request written in place with ``client.Method(max_message_size)`` is sent in
several steps, so it takes no timeout argument. Wrap its response future with
:cc:`WithTimeout <pw::rpc2::WithTimeout>` instead, passing
``WithTimeout(future, timeout)`` or ``WithTimeout(future, time_provider,
timeout)`` (where ``time_provider`` is the second argument and may use any
clock type).

A streaming call has three separate timeouts: one for starting the call, one
for its reads and writes, and one for the response to a client stream. Each is
set on its own. Setting one does not set the others.

Starting a streaming call
-------------------------
The methods that start a streaming call take a timeout too.

.. code-block:: c++

   // Server streaming: request, then timeout.
   auto reader = co_await echo_client.EchoMany({.msg = "hi"}, kTimeout);

   // Client and bidirectional streaming: only the timeout.
   auto call = co_await echo_client.Upload(kTimeout);
   if (call.status().IsDeadlineExceeded()) {
     // Could not send the start packet in time; the call was never started.
   }

This timeout covers only starting the call. Starting a call sends one packet
and does not wait for the server to answer, so the timeout expires only if the
client cannot send, for example because the transport is full. It cannot detect
a server that is unreachable or silent. If it expires, the future resolves to
``kDeadlineExceeded`` and the call is never started.

Reads and writes
----------------
A ``Reader`` or ``Writer`` waits as long as it takes. To bound each read or
write, wrap the reader or writer with :cc:`WithTimeout <pw::rpc2::WithTimeout>`.
It returns a :cc:`TimeoutReader <pw::rpc2::TimeoutReader>` or
:cc:`TimeoutWriter <pw::rpc2::TimeoutWriter>`, which owns the reader or writer
and has the same methods.

.. code-block:: c++

   auto reader = pw::rpc2::WithTimeout(std::move(plain_reader), kTimeout);
   auto response = co_await reader.Read();
   if (response.status().IsDeadlineExceeded()) {
     // Only this Read() timed out; the stream stays open.
     // Call reader.Read() again, or reader.Cancel() to end the call.
   }

   auto writer = pw::rpc2::WithTimeout(std::move(plain_writer), kTimeout);
   pw::rpc2::RpcStatus status = co_await writer.Write({.msg = "hi"});

The timeout applies to each read or write separately, and starts when
``Read()``, ``Write()``, ``WriteCopy()``, ``ReserveWrite()``, or ``Finish()`` is
called. Pass a duration as the last argument to any of those methods to override
the wrapper's timeout for a single call without changing its default or clock
provider. Stream timeouts always use
:cc:`chrono::SystemClock <pw::chrono::SystemClock>`. An operation that takes
too long resolves to ``kDeadlineExceeded``.
Only that operation is given up. The call is not cancelled:

* After a read times out, call ``Read()`` again. A message that arrives later
  is not lost.
* After a write times out, nothing was sent. The writer can write again.
* After ``Finish()`` times out, the stream is not finished. Call ``Finish()``
  again.

To end the call after a timeout, call ``Cancel()`` or, on a client, destroy the
reader.

A read timeout is how to detect a server that has gone silent. A write timeout
expires only if the client cannot send.

The response to a client stream
-------------------------------
Wrap a client-streaming call's response read with
:cc:`WithTimeout <pw::rpc2::WithTimeout>`. Because the call owns the read side,
an expired timeout abandons only that wait and leaves the call open. You can
wait again, cancel the call, or destroy it to end the RPC.

.. code-block:: c++

   auto response =
       co_await pw::rpc2::WithTimeout(plain_call.ReadResponse(), kTimeout);
   if (response.status().IsDeadlineExceeded()) {
     // Only this wait timed out; the call stays open.
     // Call plain_call.ReadResponse() again, or plain_call.Cancel() to end it.
   }

Default timeouts on a service client
------------------------------------
To apply default timeouts across a service client without repeating them at
each call site, construct the service's generated ``TimeoutClient`` or wrap an
existing client with :cc:`WithTimeout <pw::rpc2::WithTimeout>` and
:cc:`ClientTimeouts <pw::rpc2::ClientTimeouts>`:

.. code-block:: c++

   pw::rpc2::ClientTimeouts timeouts{
       .unary = kTimeout,
       .read = kTimeout,
       .write = kTimeout,
       .client_stream_response = kTimeout,
   };

   auto echo_client = Echo::TimeoutClient(client, timeouts);

   // Uses timeouts.unary by default, or an explicit per-call override.
   auto response = co_await echo_client.Echo({.msg = "hi"});
   auto fast = co_await echo_client.Echo({.msg = "hi"}, kShortTimeout);

   // Bypass defaults with the underlying Client.
   auto untimed = co_await echo_client.service_client().Echo({.msg = "hi"});

Unset fields in :cc:`ClientTimeouts <pw::rpc2::ClientTimeouts>` default to
``std::nullopt``, leaving those operations untimed:

* ``unary``: unary calls (and, in-place reservation, reserving the outbound
  buffer only).
* ``write``: starting any streaming call, and each ``Write()``, ``WriteCopy()``,
  ``ReserveWrite()``, and ``Finish()`` on the returned
  :cc:`TimeoutWriter <pw::rpc2::TimeoutWriter>`.
* ``read``: each ``Read()`` on the :cc:`TimeoutReader <pw::rpc2::TimeoutReader>`
  returned by server- and bidirectional-streaming calls.
* ``client_stream_response``: awaiting ``ReadResponse()`` on a
  :cc:`TimeoutClientStreamCall <pw::rpc2::TimeoutClientStreamCall>`. The timer
  starts when ``ReadResponse()`` is called, so streaming requests do not count
  toward the response wait. If it times out, the call stays open and
  ``ReadResponse()`` can be called again.

Individual operations on returned stream handles can also override their
default timeout by passing a duration (or ``std::nullopt`` to disable the
timeout for that single operation without starting a timer), for example
``reader.Read(timeout)``, ``writer.Write(request, timeout)``, or
``call.ReadResponse(std::nullopt)``, without changing the wrapper's default or
:cc:`chrono::SystemClock <pw::chrono::SystemClock>` ``TimeProvider``.

Errors from the peer
====================
When the peer ends a call with an error code
(:cc:`pw::rpc2::internal::ProtocolError`), ``pw_rpc2`` logs the code, and the
call completes with the :cc:`RpcCode <pw::rpc2::RpcCode>` for the action it
calls for:

..
   # LINT.IfChange(rpc2_peer_error_mapping)

* ``kCancelled``: ``CANCELLED``, ``DROPPED_WITHOUT_RESPONSE``, or
  ``METHOD_RETURNED_WITHOUT_FINISHING``.
* ``kUnavailable``: ``FAILED_TO_ALLOCATE_CALL``.
* ``kAborted``: ``FAILED_TO_ALLOCATE_CALL_RESOURCES_WHILE_RUNNING`` or
  ``SERVICE_UNREGISTERED``.
* ``kUnimplemented``: ``UNKNOWN_SERVICE``, ``UNKNOWN_METHOD``, or
  ``METHOD_TYPE_MISMATCH``.
* ``kDataError``: ``INVALID_REQUEST_PAYLOAD``.
* ``kProtocolError``: any other code, including a code that the peer may not
  send or that the protocol does not define.

..
   # LINT.ThenChange(//pw_rpc2/py/pw_rpc2/_packets.py:py_rpc2_peer_error_mapping)

Server methods
==============
A server method can see ``kEndOfStream``, ``kCancelled``, ``kClosed``,
``kWriteClosed``, ``kDisconnected``, ``kMessageTooLarge``, ``kDataError``,
``kUnimplemented`` (the client reported that the method's type doesn't match),
and ``kProtocolError`` (including when the client reuses the call's ID). For a
server method, any status other than ``kOk`` or ``kEndOfStream`` means that it
should stop working on the call, with three exceptions:

* After ``kMessageTooLarge`` or a ``kDataError`` from a write, it can send a
  different message.
* After a ``kDataError`` from a read, the next read may succeed.
* After ``kWriteClosed``, it can keep reading.
