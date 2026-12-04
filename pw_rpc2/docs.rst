.. _module-pw_rpc2:

=======
pw_rpc2
=======
.. pigweed-module::
   :name: pw_rpc2

``pw_rpc2`` is the evolution of Pigweed's Remote Procedure Call (RPC) framework
for embedded systems, redesigned from the ground up for asynchronous operations.

Built on :ref:`cooperative async primitives <module-pw_async2>` and
:ref:`transport abstractions <module-pw_transport>`, ``pw_rpc2`` provides
end-to-end backpressure, cooperatively multiplexed RPC calls, a stateful
connection model, and zero-copy packet handling.

.. note::

   ``pw_rpc2`` is under active development. C++ support includes a server and
   client, with support for making calls and defining services with either raw
   or PWPB APIs, manual async state machines or coroutines. Python support
   includes a synchronous and ``asyncio`` host client.

   Other language runtimes are planned.

----------
Highlights
----------
* **Stateful connections**: A private ``Socket`` between one client and one
  server replaces RPC1's static ``Channel``, ensuring that RPCs know when a peer
  is listening or disconnects.
* **End-to-end backpressure**: Asynchronous buffer reservations from the
  transport layer pause tasks until space becomes available, naturally
  integrating backpressure into every RPC call.
* **Zero-copy payloads**: Using :ref:`pw_buf <module-pw_buf>`, all reads and
  writes operate directly on views of transport buffers, without intermediate
  staging or copying.
* **Cooperative concurrency**: All RPC calls run in their own async2
  :ref:`Task <module-pw_async2-tasks>`, multiplexing operations on a shared
  dispatcher thread, and avoiding the global lock contention of RPC1.

-----------------
C++ documentation
-----------------
.. grid:: 3

   .. grid-item-card:: :octicon:`code-square` C++ client and server
      :link: module-pw_rpc2-cpp
      :link-type: ref
      :class-item: sales-pitch-cta-primary

      **C++ runtime mechanics.**
      How to set up and use the C++ client and server, RPC call and
      error semantics, and protobuf codegen.

   .. grid-item-card:: :octicon:`stack` C++ examples
      :link: module-pw_rpc2-examples
      :link-type: ref
      :class-item: sales-pitch-cta-primary

      **End-to-end C++ example suites.**
      Examples covering common RPC patterns and use cases.

   .. grid-item-card:: :octicon:`beaker` C++ unit testing
      :link: module-pw_rpc2-testing
      :link-type: ref
      :class-item: sales-pitch-cta-primary

      **Testing services and clients.**
      Unit test ``pw_rpc2`` services and clients in-process with
      ``TestHarness``.

--------------------
Python documentation
--------------------
.. grid:: 2

   .. grid-item-card:: :octicon:`terminal` Python client
      :link: module-pw_rpc2-python
      :link-type: ref
      :class-item: sales-pitch-cta-primary

      **Synchronous and asyncio host client.**
      Connect to a ``pw_rpc2`` server, build service clients at runtime from
      protobuf descriptors, and call unary and streaming RPCs.

   .. grid-item-card:: :octicon:`book` Python API reference
      :link: module-pw_rpc2-python-api
      :link-type: ref
      :class-item: sales-pitch-cta-primary

      **Classes, calls, and exceptions.**
      Generated reference for ``pw_rpc2`` and ``pw_rpc2.aio``.

-------------------------
Protocol and architecture
-------------------------
.. grid:: 2

   .. grid-item-card:: :octicon:`file-code` Wire protocol
      :link: module-pw_rpc2-protocol
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      **Binary framing and control plane.**
      Packet header layout, packet types, the opening handshake, and regular
      message exchange.

   .. grid-item-card:: :octicon:`alert` Error reporting
      :link: module-pw_rpc2-error-reporting
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      **Application errors in protobufs.**
      Per-method error detail, common error messages, and streaming patterns.

------------------------
Evaluation and migration
------------------------
.. grid:: 2

   .. grid-item-card:: :octicon:`info` Why RPC2?
      :link: module-pw_rpc2-why
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      **Architectural departures from RPC1.**
      Why RPC2 was created: the history behind RPC, pain points with RPC1,
      and modernization and evolution.

   .. grid-item-card:: :octicon:`git-compare` RPC1 vs. RPC2
      :link: module-pw_rpc2-comparison
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      **Choosing the right RPC framework.**
      Trade-offs between RPC1 and RPC2, with a guide on when to use which.

.. grid:: 2

   .. grid-item-card:: :octicon:`plug` RPC1 service adapter
      :link: module-pw_rpc-rpc2-adapter
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      **Incremental migration from RPC1.**
      Serve existing ``pw_rpc`` C++ services from a ``pw_rpc2`` server without
      modifying service implementations or ``.proto`` files.

   .. grid-item-card:: :octicon:`meter` Extended size report
      :link: module-pw_rpc2-size_report
      :link-type: ref
      :class-item: sales-pitch-cta-secondary

      **Flash and RAM footprint.**
      Bloaty size reports for the core server, client, combined endpoints, and
      generated raw/PWPB services and clients.

.. toctree::
   :maxdepth: 1
   :hidden:

   C++ client and server <cpp>
   C++ examples <examples>
   C++ Unit testing <testing>
   Python client <python>
   Python API reference <python_api>
   Wire protocol <protocol>
   Error reporting <error_reporting>
   Why RPC2? <why>
   RPC1 vs. RPC2 <comparison>
   RPC1 service adapter <pw://pw_rpc/rpc2_adapter.html>
   Extended size report <size_report>
