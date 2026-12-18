// Copyright 2024 The Pigweed Authors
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

#include <bitset>
#include <variant>

#include "pw_bluetooth/hci_common.emb.h"
#include "pw_bluetooth_proxy/acl_snapshot.h"
#include "pw_bluetooth_proxy/basic_mode_channel_config.h"
#include "pw_bluetooth_proxy/gatt_notify_channel.h"
#include "pw_bluetooth_proxy/internal/acl_data_channel.h"
#include "pw_bluetooth_proxy/internal/hci_transport.h"
#include "pw_bluetooth_proxy/internal/l2cap_channel_manager.h"
#include "pw_bluetooth_proxy/l2cap_channel_common.h"
#include "pw_bluetooth_proxy/l2cap_coc.h"
#include "pw_bluetooth_proxy/l2cap_snapshot.h"
#include "pw_bluetooth_proxy/l2cap_status_delegate.h"
#include "pw_function/function.h"
#include "pw_multibuf/multibuf.h"
#include "pw_status/status.h"
#include "pw_sync/lock_annotations.h"
#include "pw_sync/mutex.h"

#if PW_BLUETOOTH_PROXY_ASYNC == 0
#include "pw_bluetooth_proxy/internal/proxy_host_sync.h"

// TODO: b/472522742 - Forward-declare the dispatcher until downstream support
// for pw_async2 is resolved.
namespace pw::async2 {
class Dispatcher;
}  // namespace pw::async2
#else
#include "pw_async2/dispatcher.h"
#include "pw_bluetooth_proxy/internal/proxy_host_async.h"
#endif  // PW_BLUETOOTH_PROXY_ASYNC

/// Lightweight proxy for augmenting Bluetooth functionality
namespace pw::bluetooth::proxy {

/// Emitted when `ProxyHost` resets. Applying it restores a default snapshot.
struct ProxyHostReset {};

using ProxyHostStateUpdate = std::variant<AclConnectionSnapshot,
                                          AclConnectionRemoved,
                                          AclBufferSizeSnapshot,
                                          L2capSignalingStateSnapshot,
                                          L2capSignalingStateRemoved,
                                          L2capChannelSnapshot,
                                          L2capChannelRemoved,
                                          ProxyHostReset>;

using ProxyHostStateUpdateCallback =
    Function<void(const ProxyHostStateUpdate& update)>;

struct ProxyHostSnapshot {
  AclSnapshot acl;
  L2capSnapshot l2cap;

  /// Applies incremental state updates in-place to the subsystem snapshots.
  Status ApplyStateUpdate(const ProxyHostStateUpdate& update);
};

/// @module{pw_bluetooth_proxy}

/// `ProxyHost` acts as the main coordinator for proxy functionality. After
/// creation, the container then passes packets through the proxy.
class ProxyHost : public L2capChannelManagerInterface {
 public:
  /// Creates an `ProxyHost` that will process HCI packets.
  ///
  /// Constructor for dynamic credit sharing mode.
  ///
  /// In this mode, both host and proxy share the single pool of available
  /// credits from the controller. Packets are queued when credits are
  /// exhausted. Important note, all packets sent in this mode from host that
  /// don't have a `release_fn` can be copied and queued using allocator.
  ///
  /// @warning Limitation: If a host packet's `release_fn` attempts to send more
  /// host packets, it will deadlock.
  // TODO: b/505912880 - Fix deadlock when release_fn sends packets.
  ///
  /// @param[in] send_to_host_fn - Called by proxy to send a H4 HCI packet to
  /// the host side.
  /// @param[in] send_to_controller_fn - Called by proxy to send a H4 HCI packet
  /// to the controller side.
  /// @param[in] allocator - General purpose allocator to use for internal
  /// packet buffers and objects. On multi-threaded systems this should be a
  /// SynchronizedAllocator. Must outlive `ProxyHost` and any `H4PacketWithH4`
  /// packets emitted by it.
  ProxyHost(pw::Function<void(H4PacketWithHci&& packet)>&& send_to_host_fn,
            pw::Function<void(H4PacketWithH4&& packet)>&& send_to_controller_fn,
            pw::Allocator& allocator,
            ProxyHostStateUpdateCallback state_update_callback = nullptr);

  /// Constructor for fixed credit reservation mode.
  ///
  /// In this mode, a fixed number of credits are reserved for the proxy, and
  /// the rest are passed to the host.
  ///
  /// @param[in] send_to_host_fn - Called by proxy to send a H4 HCI packet to
  /// the host side.
  /// @param[in] send_to_controller_fn - Called by proxy to send a H4 HCI packet
  /// to the controller side.
  /// @param[in] le_acl_credits_to_reserve - How many buffers to reserve for the
  /// proxy out of any LE ACL buffers received from controller.
  /// @param[in] br_edr_acl_credits_to_reserve - How many buffers to reserve for
  /// the proxy out of any BR/EDR ACL buffers received from controller.
  /// @param[in] allocator - General purpose allocator to use for internal
  /// packet buffers and objects. On multi-threaded systems this should be a
  /// SynchronizedAllocator. Must outlive `ProxyHost` and any `H4PacketWithH4`
  /// packets emitted by it. Must not be null.
  ProxyHost(pw::Function<void(H4PacketWithHci&& packet)>&& send_to_host_fn,
            pw::Function<void(H4PacketWithH4&& packet)>&& send_to_controller_fn,
            uint16_t le_acl_credits_to_reserve,
            uint16_t br_edr_acl_credits_to_reserve,
            pw::Allocator* allocator,
            ProxyHostStateUpdateCallback state_update_callback = nullptr);

  ProxyHost() = delete;
  ProxyHost(const ProxyHost&) = delete;
  ProxyHost& operator=(const ProxyHost&) = delete;
  ProxyHost(ProxyHost&&) = delete;
  ProxyHost& operator=(ProxyHost&&) = delete;
  /// Deregisters all channels, and if any channels are not yet closed, closes
  /// them and sends `L2capChannelEvent::kChannelClosedByOther`.
  ~ProxyHost() override;

  // ##### Configuration APIs

  /// Configures whether a specific HCI event should be blocked from reaching
  /// the host. By default, no events are blocked.
  ///
  /// @param[in] event_code The HCI event code to filter.
  /// @param[in] blocked    True to block the event, false to allow it.
  void SetEventBlocked(emboss::EventCode event_code, bool blocked);

  /// Configures whether a specific LE Meta subevent should be blocked from
  /// reaching the host. By default, no subevents are blocked.
  ///
  /// @param[in] subevent_code The LE Meta subevent code to filter.
  /// @param[in] blocked       True to block the subevent, false to allow it.
  void SetLeSubeventBlocked(emboss::LeSubEventCode subevent_code, bool blocked);

  /// Resets all filters, allowing all events and subevents to pass through.
  void ResetFilters();

  /// Checks if a specific HCI event is currently blocked.
  bool IsEventBlocked(emboss::EventCode event_code) const;

  /// Checks if a specific LE Meta subevent is currently blocked.
  bool IsLeSubeventBlocked(emboss::LeSubEventCode subevent_code) const;

#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  // ##### Offload Recovery & Snapshot APIs

  /// Restores ACL and L2CAP state from a previously saved snapshot.
  ///
  /// @note Must be called during initialization before packet traffic is
  /// processed. The caller must ensure that the @p snapshot object remains
  /// valid and in scope until CompleteRecovery() returns.
  ///
  /// @param[in] snapshot State container to restore from.
  /// @returns
  /// * @OK: State restored successfully.
  /// * @INVALID_ARGUMENT: Snapshot pointer is null or an ACL connection
  /// required by L2CAP has not been restored, indicating that the ACL and
  /// L2CAP snapshots are inconsistent with each other.
  /// * @DATA_LOSS: Snapshot was marked incomplete or invalid.
  /// * @RESOURCE_EXHAUSTED: ACL connection capacity or deferred credit refund
  /// capacity was exceeded.
  Status RecoverFromSnapshot(const ProxyHostSnapshot* snapshot);

  /// Sends the host ACL credit refunds for packets dropped while queued.
  void InitiateAclCreditResynchronization();

  /// Completes offload recovery and clears the stored snapshot state.
  ///
  /// @note Must be called at the end of the recovery window before packet
  /// traffic is processed.
  void CompleteRecovery();
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY

  // ##### Container API
  // Containers are expected to call these functions (in addition to ctor).

  /// Called by container to ask proxy to handle an H4 HCI packet sent from the
  /// host side towards the controller side. Proxy will in turn call the
  /// `send_to_controller_fn` provided during construction to pass the packet
  /// on to the controller. Some packets may be modified, added, queued, or
  /// removed.
  ///
  /// To support all of its current functionality, the proxy host needs at least
  /// the following from-host packets passed through it. Other valid packets are
  /// passed on with unmodified contents (subject to the async-dispatch and
  /// allocation behavior below), though malformed L2CAP signaling frames on
  /// tracked connections are dropped even without client channels or
  /// `L2capStatusDelegate`. Containers can therefore choose to pass all
  /// from-host packets through the proxy host.
  ///
  /// HCI ACL Data packets:
  /// - In dynamic credit sharing mode: all ACL data packets on tracked
  ///   connections (required for shared controller ACL credit accounting and
  ///   queueing, in addition to the features below).
  /// - On connections with proxy-managed channels (both credit modes): all ACL
  ///   data packets (required to prevent interleaving proxy packets between
  ///   fragments of a host L2CAP PDU, for fair
  ///   `HCI_Number_Of_Completed_Packets` credit attribution, to close
  ///   proxy-managed channels immediately on host-sent
  ///   `L2CAP_DISCONNECTION_REQ` (BR/EDR CID `0x0001` or LE CID `0x0005`) and
  ///   on host-sent `L2CAP_DISCONNECTION_RSP` as a fallback if a
  ///   controller-sent `L2CAP_DISCONNECTION_REQ` was missed or fragmented
  ///   (remote-initiated disconnects otherwise close on controller-sent
  ///   `L2CAP_DISCONNECTION_REQ`), and to deliver packets to basic-mode
  ///   channels with a `payload_from_host_fn` callback).
  /// - If using `L2capStatusDelegate` (both credit modes): BR/EDR L2CAP
  ///   signaling packets (CID `0x0001`) on all tracked connections (required
  ///   for `L2CAP_CONNECTION_REQ`, `L2CAP_CONNECTION_RSP`,
  ///   `L2CAP_CONFIGURATION_REQ`, `L2CAP_CONFIGURATION_RSP`,
  ///   `L2CAP_DISCONNECTION_REQ`, and `L2CAP_DISCONNECTION_RSP`;
  ///   `L2capStatusDelegate` does not currently handle credit-based L2CAP
  ///   channels).
  /// - When filtering ACL packets in fixed credit reservation mode: if the
  ///   first fragment of any fragmented L2CAP PDU (including a fragmented
  ///   signaling PDU) is passed on a tracked connection, all continuing
  ///   fragments (`CONTINUING_FRAGMENT`, which have no L2CAP header or CID)
  ///   for that PDU must also be passed. Otherwise, host fragmentation tracking
  ///   remains in progress on that connection and stalls all proxy TX across
  ///   every connection sharing that transport.
  ///
  /// HCI Command packets:
  /// - `HCI_Reset` command (7.3.2), unless the container calls `Reset()`
  ///   directly on controller reset. In async mode, `Reset()` is not ordered
  ///   against queued off-dispatcher packets, so callers invoking `Reset()`
  ///   directly must ensure previously queued packets have been drained by the
  ///   dispatcher first.
  ///
  /// @pre Calls to this function must be serialized (one packet at a time; it
  /// must not be called concurrently or reentrantly). In async mode
  /// (`PW_BLUETOOTH_PROXY_ASYNC != 0`), `SetDispatcher()` must be called before
  /// invoking this function.
  ///
  /// In async mode (`PW_BLUETOOTH_PROXY_ASYNC != 0`), this function may be
  /// called from any thread:
  /// - When called from the dispatcher thread, the packet is handled
  ///   synchronously with no thread hop or async-dispatch copy.
  /// - When called from another thread, the packet is sent to the dispatcher
  ///   thread over a bounded internal channel to be handled asynchronously (so
  ///   `send_to_controller_fn` runs on the dispatcher thread). This may block
  ///   the calling thread until the dispatcher thread drains the channel, and
  ///   copies the packet using the proxy's `allocator` if no `release_fn` is
  ///   set.
  ///
  /// @warning
  /// - In async mode, do not mix calls from the dispatcher thread and
  ///   non-dispatcher threads unless previously queued packets have been
  ///   drained by the dispatcher. A dispatcher-thread call bypasses the
  ///   internal channel and executes synchronously, which can reorder packets
  ///   even when calls are strictly serialized.
  /// - A `release_fn` attached to @p h4_packet must not call
  ///   `HandleH4HciFromHost()`; doing so violates serialization and deadlocks
  ///   in dynamic credit sharing sync mode.
  ///
  /// @param[in] h4_packet The H4 HCI packet from the host. Providing a
  ///                      `release_fn` avoids copying the packet buffer when
  ///                      queued in dynamic credit sharing mode or called from
  ///                      a non-dispatcher thread in async mode; however, the
  ///                      caller must keep the backing buffer valid and
  ///                      unmodified after `HandleH4HciFromHost()` returns
  ///                      until `release_fn` is invoked (which may happen
  ///                      asynchronously on the dispatcher thread, when drained
  ///                      or dropped in dynamic credit sharing mode, or when
  ///                      `send_to_controller_fn` releases the packet). If
  ///                      `release_fn` is not set, those paths copy the packet
  ///                      using the proxy's `allocator` with an internal
  ///                      deallocating `release_fn` (so `send_to_controller_fn`
  ///                      will see `HasReleaseFn() == true`) and drop the
  ///                      packet if allocation fails. In dynamic credit sharing
  ///                      mode, a packet can also be dropped if the internal
  ///                      queue fails to allocate, even when `release_fn` is
  ///                      set.
  void HandleH4HciFromHost(H4PacketWithH4&& h4_packet);

  /// Called by container to ask proxy to handle a H4 packet sent from the
  /// controller side towards the host side. Proxy will in turn call the
  /// `send_to_host_fn` provided during construction to pass the packet on to
  /// the host. Some packets may be modified, added, or removed.
  ///
  /// To support all of its current functionality, the proxy host needs at least
  /// the following from-controller packets passed through it. It will pass on
  /// all other packets, so containers can choose to just pass all
  /// from-controller packets through the proxy host.
  ///
  /// All packets of this type:
  /// - L2CAP over ACL packets (specifically those addressed to channels managed
  ///   by the proxy host, including signaling packets)
  ///
  /// HCI_Command_Complete events (7.7.14) containing return parameters for
  /// these commands:
  /// - HCI_LE_Read_Buffer_Size [v1] command (7.8.2)
  /// - HCI_LE_Read_Buffer_Size [v2] command (7.8.2)
  ///
  /// These HCI event packets:
  /// - HCI_Number_Of_Completed_Packets event (7.7.19)
  /// - HCI_Disconnection_Complete event (7.7.5)
  ///
  /// Container is required to call this function synchronously (one packet at a
  /// time).
  ///
  /// If using async mode, this function must only be called from the thread
  /// that the dispatcher is running on.
  void HandleH4HciFromController(H4PacketWithHci&& h4_packet);

  /// Called when an HCI_Reset Command packet is observed. Proxy resets its
  /// internal state. Deregisters all channels, and if any channels are not yet
  /// closed, closes them and sends `L2capChannelEvent::kReset`.
  ///
  /// May also be called by container to notify proxy that the Bluetooth system
  /// is being otherwise reset.
  ///
  /// When recovery is enabled, emits `ProxyHostReset` to the state update
  /// callback so that persisted snapshots are cleared.
  ///
  /// Note: Resetting the proxy does not reset configured event filters. Use
  /// `ResetFilters()` to clear them.
  ///
  /// Warning: Outstanding H4 packets are not invalidated upon reset. If they
  /// are destructed post-reset, packets generated post-reset are liable to be
  /// overwritten prematurely.
  void Reset();

  // ##### Container async API

  /// Sets dispatcher to use to run asynchronous tasks.
  ///
  /// The dispatcher must outlive the ProxyHost and any clients. This method
  /// must called from the thread the dispatcher will run on.
  ///
  /// @returns
  /// * @OK: Dispatcher is ready to run tasks.
  /// * @FAILED_PRECONDITION: Dispatcher is already set.
  /// * @UNIMPLEMENTED: PW_BLUETOOTH_PROXY_ASYNC is not enabled.
  Status SetDispatcher(async2::Dispatcher& dispatcher);

  // ##### Client APIs

  /// Register for notifications of connection and disconnection for a
  /// particular L2cap service identified by its PSM.
  ///
  /// @param[in] delegate   A delegate that will be notified when a successful
  ///                       L2cap connection is made on its PSM. Note: This
  ///                       must outlive the ProxyHost.
  void RegisterL2capStatusDelegate(L2capStatusDelegate& delegate);

  /// Unregister a service delegate.
  ///
  /// @param[in] delegate   The delegate to unregister. Must have been
  ///                       previously registered.
  void UnregisterL2capStatusDelegate(L2capStatusDelegate& delegate);

  /// Returns an L2CAP connection-oriented channel that supports writing to and
  /// reading from a remote peer.
  ///
  /// @param[in] rx_multibuf_allocator  Provides the allocator the channel will
  ///                                   use for its Rx buffers (for both
  ///                                   queueing and returning to the client).
  ///
  /// @param[in] connection_handle      The connection handle of the remote
  ///                                   peer.
  ///
  /// @param[in] rx_config              Parameters applying to reading packets.
  ///                                   See `l2cap_coc.h` for details.
  ///
  /// @param[in] tx_config              Parameters applying to writing packets.
  ///                                   See `l2cap_coc.h` for details.
  ///
  /// @param[in] receive_fn             Read callback to be invoked on Rx SDUs.
  ///
  /// @param[in] event_fn               Handle asynchronous events such as
  ///                                   errors and flow control events
  ///                                   encountered by the channel. See
  ///                                   `l2cap_channel_common.h`.
  ///                                   Must outlive the channel and remain
  ///                                   valid until the channel destructor
  ///                                   returns.
  ///
  /// In sync mode (`PW_BLUETOOTH_PROXY_ASYNC == 0`), destroying or
  /// move-assigning the returned channel blocks until its callbacks running on
  /// other threads return. Do not destroy or move-assign it while holding a
  /// lock that its callbacks acquire, or from a thread that a callback waits
  /// on. Destroying or move-assigning it from within one of its own callbacks
  /// is allowed.
  ///
  /// @returns @Result{the channel}
  /// * @INVALID_ARGUMENT: Arguments are invalid. Check the logs.
  /// * @UNAVAILABLE: A channel could not be created because no memory was
  ///   available to accommodate an additional ACL connection.
  ///
  /// @deprecated use InterceptCreditBasedFlowControlChannel instead.
  pw::Result<L2capCoc> AcquireL2capCoc(
      multibuf::MultiBufAllocator& rx_multibuf_allocator,
      uint16_t connection_handle,
      L2capCoc::CocConfig rx_config,
      L2capCoc::CocConfig tx_config,
      Function<void(multibuf::MultiBuf&& payload)>&& receive_fn,
      ChannelEventCallback&& event_fn);

  /// Returns an L2CAP channel operating in basic mode that supports writing to
  /// and reading from a remote peer.
  ///
  /// @param[in] rx_multibuf_allocator      Provides the allocator the channel
  ///                                       will use for its Rx buffers (for
  ///                                       both queueing and  returning to the
  ///                                       client).
  ///
  /// @param[in] connection_handle          The connection handle of the remote
  ///                                       peer.
  ///
  /// @param[in] local_cid                  L2CAP channel ID of the local
  ///                                       endpoint.
  ///
  /// @param[in] remote_cid                 L2CAP channel ID of the remote
  ///                                       endpoint.
  ///
  /// @param[in] transport                  Logical link transport type.
  ///
  /// @param[in] payload_from_controller_fn Read callback to be invoked on Rx
  ///                                       SDUs. If a multibuf is returned by
  ///                                       the callback, it is copied into the
  ///                                       payload to be forwarded to the host.
  ///                                       Optional null return indicates
  ///                                       packet was handled and no forwarding
  ///                                       is required.
  ///
  /// @param[in] payload_from_host_fn       Read callback to be invoked on Tx
  ///                                       SDUs. If a multibuf is returned by
  ///                                       the callback, it is copied into the
  ///                                       payload to be forwarded to the
  ///                                       controller. Optional null return
  ///                                       indicates packet was handled and no
  ///                                       forwarding is required.
  ///
  /// @param[in] event_fn                   Handle asynchronous events such as
  ///                                       errors and flow control events
  ///                                       encountered by the channel. See
  ///                                       `l2cap_channel_common.h`.
  ///                                       Must outlive the channel and remain
  ///                                       valid until the channel destructor
  ///                                       returns.
  ///
  /// In sync mode (`PW_BLUETOOTH_PROXY_ASYNC == 0`), destroying or
  /// move-assigning the returned channel blocks until its callbacks running on
  /// other threads return. Do not destroy or move-assign it while holding a
  /// lock that its callbacks acquire, or from a thread that a callback waits
  /// on. Destroying or move-assigning it from within one of its own callbacks
  /// is allowed.
  ///
  /// @returns @Result{the channel}
  /// * @INVALID_ARGUMENT: Arguments are invalid. Check the logs.
  /// * @UNAVAILABLE: A channel could not be created because no memory was
  ///   available to accommodate an additional ACL connection.
  ///
  /// @deprecated use InterceptBasicModeChannel instead.
  pw::Result<BasicL2capChannel> AcquireBasicL2capChannel(
      multibuf::MultiBufAllocator& rx_multibuf_allocator,
      uint16_t connection_handle,
      uint16_t local_cid,
      uint16_t remote_cid,
      AclTransportType transport,
      OptionalPayloadReceiveCallback&& payload_from_controller_fn,
      OptionalPayloadReceiveCallback&& payload_from_host_fn,
      ChannelEventCallback&& event_fn);

  /// Returns a GATT Notify channel channel that supports sending notifications
  /// to a particular connection handle and attribute.
  ///
  /// @param[in] connection_handle  The connection handle of the peer to notify.
  ///                               Maximum valid connection handle is 0x0EFF.
  ///
  /// @param[in] attribute_handle   The attribute handle the notify should be
  ///                               sent on. Cannot be 0.
  ///
  /// @param[in] event_fn           Handle asynchronous events such as errors
  ///                               and flow control events encountered by the
  ///                               channel. See `l2cap_channel_common.h`. Must
  ///                               outlive the channel and remain valid until
  ///                               the channel destructor returns.
  ///
  /// In sync mode (`PW_BLUETOOTH_PROXY_ASYNC == 0`), destroying or
  /// move-assigning the returned channel blocks until its callbacks running on
  /// other threads return. Do not destroy or move-assign it while holding a
  /// lock that its callbacks acquire, or from a thread that a callback waits
  /// on. Destroying or move-assigning it from within one of its own callbacks
  /// is allowed.
  ///
  /// @returns @Result{the channel}
  /// * @INVALID_ARGUMENT: Arguments are invalid. Check the logs.
  /// * @UNAVAILABLE: A channel could not be created because no memory was
  ///   available to accommodate an additional ACL connection.
  pw::Result<GattNotifyChannel> AcquireGattNotifyChannel(
      int16_t connection_handle,
      uint16_t attribute_handle,
      ChannelEventCallback&& event_fn);

  /// Indicates whether the proxy has the capability of sending LE ACL packets.
  /// Note that this indicates intention, so it can be true even if the proxy
  /// has not yet or has been unable to reserve credits from the host.
  bool HasSendLeAclCapability() const;

  /// Indicates whether the proxy has the capability of sending BR/EDR ACL
  /// packets. Note that this indicates intention, so it can be true even if the
  /// proxy has not yet or has been unable to reserve credits from the host.
  bool HasSendBrEdrAclCapability() const;

  /// Returns the number of available LE ACL send credits for the proxy.
  /// Can be zero if the controller has not yet been initialized by the host.
  uint16_t GetNumFreeLeAclPackets() const;

  /// Returns the number of available BR/EDR ACL send credits for the proxy.
  /// Can be zero if the controller has not yet been initialized by the host.
  uint16_t GetNumFreeBrEdrAclPackets() const;

  /// Returns the max number of simultaneous LE ACL connections supported.
  static constexpr size_t GetMaxNumAclConnections() {
    return AclDataChannel::GetMaxNumAclConnections();
  }

 private:
  friend class internal::ProxyHostImpl;

  /// @copydoc ProxyHost::HandleH4HciFromHost
  void DoHandleH4HciFromHost(H4PacketWithH4&& h4_packet);

  /// @copydoc ProxyHost::HandleH4HciFromController
  void DoHandleH4HciFromController(H4PacketWithHci&& h4_packet);

  /// @copydoc ProxyHost::Reset
  void DoReset();

  /// @copydoc ProxyHost::RegisterL2capStatusDelegate
  void DoRegisterL2capStatusDelegate(L2capStatusDelegate& delegate);

  /// @copydoc ProxyHost::UnregisterL2capStatusDelegate
  void DoUnregisterL2capStatusDelegate(L2capStatusDelegate& delegate);

  /// @copydoc ProxyHost::AcquireL2capCoc
  pw::Result<L2capCoc> DoAcquireL2capCoc(
      multibuf::MultiBufAllocator& rx_multibuf_allocator,
      uint16_t connection_handle,
      L2capCoc::CocConfig rx_config,
      L2capCoc::CocConfig tx_config,
      Function<void(multibuf::MultiBuf&& payload)>&& receive_fn,
      ChannelEventCallback&& event_fn);

  /// @copydoc ProxyHost::AcquireBasicL2capChannel
  pw::Result<BasicL2capChannel> DoAcquireBasicL2capChannel(
      multibuf::MultiBufAllocator& rx_multibuf_allocator,
      uint16_t connection_handle,
      uint16_t local_cid,
      uint16_t remote_cid,
      AclTransportType transport,
      OptionalPayloadReceiveCallback&& payload_from_controller_fn,
      OptionalPayloadReceiveCallback&& payload_from_host_fn,
      ChannelEventCallback&& event_fn);

  /// @copydoc ProxyHost::AcquireGattNotifyChannel
  pw::Result<GattNotifyChannel> DoAcquireGattNotifyChannel(
      int16_t connection_handle,
      uint16_t attribute_handle,
      ChannelEventCallback&& event_fn);

  /// @copydoc ProxyHost::HasSendLeAclCapability
  bool DoHasSendLeAclCapability() const;

  /// @copydoc ProxyHost::HasSendBrEdrAclCapability
  bool DoHasSendBrEdrAclCapability() const;

  /// @copydoc ProxyHost::GetNumFreeLeAclPackets
  uint16_t DoGetNumFreeLeAclPackets() const;

  /// @copydoc ProxyHost::GetNumFreeBrEdrAclPackets
  uint16_t DoGetNumFreeBrEdrAclPackets() const;

  // Handle HCI Event packet from the controller.
  void HandleEventFromController(H4PacketWithHci&& h4_packet);

  // Handle HCI Event packet from the host.
  void HandleEventFromHost(H4PacketWithH4&& h4_packet);

  // Handle HCI ACL data packet from the controller.
  void HandleAclFromController(H4PacketWithHci&& h4_packet);

  // Process an LE_META_EVENT
  bool HandleLeMetaEvent(H4PacketWithHci& h4_packet);

  // Process a Command_Complete event.
  bool HandleCommandCompleteEvent(H4PacketWithHci& h4_packet);

  // Handle HCI Command packet from the host.
  void HandleCommandFromHost(H4PacketWithH4&& h4_packet);

  // Handle HCI ACL data packet from the host.
  void HandleAclFromHost(H4PacketWithH4&& h4_packet);

  // Called when any type of connection complete event is received.
  void OnConnectionCompleteSuccess(uint16_t connection_handle,
                                   AclTransportType transport);

  // AclDataChannel callback for when new ACL TX credits are received and more
  // L2CAP packets can be sent.
  void OnAclTxCredits();

  // L2capChannelManagerInterface override:
  Result<UniquePtr<ChannelProxy>> DoInterceptBasicModeChannel(
      BasicModeChannelConfig config,
      BufferReceiveFunction&& payload_from_controller_fn,
      BufferReceiveFunction&& payload_from_host_fn,
      ChannelEventCallback&& event_fn) override;

  Result<UniquePtr<ChannelProxy>> InternalDoInterceptBasicModeChannel(
      BasicModeChannelConfig config,
      BufferReceiveFunction&& payload_from_controller_fn,
      BufferReceiveFunction&& payload_from_host_fn,
      ChannelEventCallback&& event_fn);

  Result<UniquePtr<ChannelProxy>> DoInterceptCreditBasedFlowControlChannel(
      ConnectionHandle connection_handle,
      ConnectionOrientedChannelConfig rx_config,
      ConnectionOrientedChannelConfig tx_config,
      MultiBufReceiveFunction&& receive_fn,
      ChannelEventCallback&& event_fn) override;

  // Implementation-specific details that may vary between sync and async modes.
  internal::ProxyHostImpl impl_;

  // For sending non-ACL data to the host and controller. ACL traffic shall be
  // sent through the `acl_data_channel_`.
  HciTransport hci_transport_;

  // Owns management of the LE ACL data channel.
  AclDataChannel acl_data_channel_;

  // Keeps track of the L2CAP-based channels managed by the proxy.
  L2capChannelManager l2cap_channel_manager_;

  mutable sync::Mutex filter_mutex_;

  // Storage for blocked events (256 bits for 256 possible codes)
  std::bitset<256> blocked_events_ PW_GUARDED_BY(filter_mutex_);
  std::bitset<256> blocked_le_subevents_ PW_GUARDED_BY(filter_mutex_);

#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  // Forwards a registered `state_update_callback_` to the ACL and L2CAP
  // subsystems.
  void SetUpStateUpdateCallbacks();

  // State update callback for offload recovery persistence.
  ProxyHostStateUpdateCallback state_update_callback_;
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
};

}  // namespace pw::bluetooth::proxy
