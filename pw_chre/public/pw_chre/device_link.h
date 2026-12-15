// Copyright 2026 The Pigweed Authors
//
// Licensed under the Apache License, Version 2.0 (the "License"); you may not
// use this file except in compliance with the License. You may obtain a copy of
// the License at
//
//     https://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
// WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
// License for the specific language governing permissions and limitations under
// the License.
#pragma once

#include <cstddef>
#include <cstdint>

#include "chre/util/message_proxy_transport.h"
#include "chre/util/system/message_common.h"
#include "pw_allocator/allocator.h"
#include "pw_allocator/unique_ptr.h"
#include "pw_bytes/span.h"
#include "pw_function/function.h"

namespace pw::chre {

/// `MessageProxyTransport` implementation that serializes outbound CHRE
/// `MessageProxy` events into wire packets passed to `TxByteSender`, and
/// injects inbound wire packets via the inherited `deserializeAndInject()`.
///
/// Limitation: Multi-hub bridging covers hub and endpoint registration
/// (`onHub*`, `onEndpoint*`, and `onSessionOpenRequest`). Because CHRE's
/// `MessageProxyTransport` callbacks for `sendMessage()`, `onSessionOpened()`,
/// and `onSessionClosed()` do not carry a source hub ID, sessions and data
/// currently assume a single local hub (`local_hub_id`).
class DeviceLink : public ::chre::MessageProxyTransport {
 public:
  /// Sends one serialized wire packet to the remote peer.
  /// Returns `true` if the bytes were accepted by the underlying link.
  using TxByteSender = pw::Function<bool(pw::ConstByteSpan)>;

  /// Constructs a `DeviceLink`.
  ///
  /// Thread safety: `chre::message::MessageRouter` is thread-safe and may
  /// invoke `MessageProxy` callbacks concurrently from multiple threads (for
  /// example, the CHRE event loop thread and the transport RX thread during
  /// `PeerRole::Secondary` `syncLocalHubs()`). `DeviceLink` invokes
  /// `allocator` and `tx_sender` without internal locking, and
  /// `pw::Allocator` is not thread-safe by default. Callers must provide a
  /// thread-safe `pw::Allocator` (such as
  /// `pw::allocator::SynchronizedAllocator`) and a thread-safe `tx_sender`,
  /// or serialize calls externally.
  ///
  /// @param role `PeerRole::Primary` to announce local hubs on
  ///     `MessageProxy::onTransportReady()`; `PeerRole::Secondary` to wait for
  ///     the peer's hub registration before announcing back.
  /// @param local_hub_id Hub ID stamped into outbound packet headers for
  ///     callbacks that do not carry a source hub ID (`sendMessage`,
  ///     `onSessionOpened`, `onSessionClosed`). Multi-hub bridging covers
  ///     registration only; sessions and data assume this single local hub.
  /// @param tx_sender Transmit callback invoked once per outbound wire packet.
  ///     Must be thread-safe unless all `DeviceLink` calls are externally
  ///     serialized.
  /// @param allocator Allocator used to build transient outbound wire buffers.
  ///     Each buffer is freed before `Send()` returns. Must be thread-safe
  ///     (for example, `pw::allocator::SynchronizedAllocator`) unless all
  ///     `DeviceLink` calls are externally serialized.
  DeviceLink(PeerRole role,
             ::chre::message::MessageHubId local_hub_id,
             TxByteSender tx_sender,
             pw::Allocator& allocator);

  ~DeviceLink() override = default;

  // ::chre::MessageProxyTransport implementation.

  PeerRole getPeerRole() const override;

  bool sendMessage(::chre::message::MessageHubId dest_hub_id,
                   uint16_t session_id,
                   const void* data,
                   size_t size,
                   uint32_t message_type,
                   uint32_t permissions) override;

  void onHubRegistered(const ::chre::message::MessageHubInfo& info) override;

  void onHubUnregistered(::chre::message::MessageHubId hub_id) override;

  void onEndpointRegistered(::chre::message::MessageHubId hub_id,
                            const ::chre::message::EndpointInfo& info) override;

  void onEndpointUnregistered(::chre::message::MessageHubId hub_id,
                              ::chre::message::EndpointId endpoint_id) override;

  void onEndpointService(::chre::message::MessageHubId hub_id,
                         ::chre::message::EndpointId endpoint_id,
                         const ::chre::message::ServiceInfo& service) override;

  void onEndpointReady(::chre::message::MessageHubId hub_id,
                       ::chre::message::EndpointId endpoint_id) override;

  void onSessionOpenRequest(::chre::message::MessageHubId dest_hub_id,
                            const ::chre::message::Session& session) override;

  void onSessionOpened(::chre::message::MessageHubId dest_hub_id,
                       ::chre::message::SessionId session_id) override;

  void onSessionClosed(::chre::message::MessageHubId dest_hub_id,
                       ::chre::message::SessionId session_id,
                       ::chre::message::Reason reason) override;

#ifdef CHRE_DATA_FLOW_SUPPORT_ENABLED
  void onRegisterDataFlowSink(
      ::chre::message::MessageHubId hub_id,
      ::chre::message::DataFlowSinkRegistration&& registration) override;
  void onDataFlowSinkUnregistered(
      ::chre::message::MessageHubId hub_id,
      const ::chre::message::DataFlowSinkUnregistration& unregistration)
      override;
  void onDataFlowStopped(
      ::chre::message::MessageHubId hub_id,
      const ::chre::message::DataFlowStopped& stopped) override;
  void onDataFlowAlert(::chre::message::MessageHubId hub_id,
                       const ::chre::message::DataFlowAlert& alert) override;
#endif  // CHRE_DATA_FLOW_SUPPORT_ENABLED

 private:
  bool CheckTxSender() const;
  bool Send(pw::UniquePtr<std::byte[]> packet, size_t size);

  PeerRole role_;
  ::chre::message::MessageHubId local_hub_id_;
  TxByteSender tx_sender_;
  pw::Allocator& allocator_;
};

}  // namespace pw::chre
