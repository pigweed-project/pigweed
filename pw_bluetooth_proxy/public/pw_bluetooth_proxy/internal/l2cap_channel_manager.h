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

#include <functional>
#include <optional>

#include "pw_allocator/allocator.h"
#include "pw_bluetooth_proxy/basic_l2cap_channel.h"
#include "pw_bluetooth_proxy/config.h"
#include "pw_bluetooth_proxy/gatt_notify_channel.h"
#include "pw_bluetooth_proxy/internal/acl_data_channel.h"
#include "pw_bluetooth_proxy/internal/l2cap_channel.h"
#include "pw_bluetooth_proxy/internal/l2cap_logical_link.h"
#include "pw_bluetooth_proxy/internal/l2cap_signaling_channel.h"
#include "pw_bluetooth_proxy/internal/l2cap_status_tracker.h"
#include "pw_bluetooth_proxy/internal/locked_l2cap_channel.h"
#include "pw_bluetooth_proxy/internal/mutex.h"
#include "pw_bluetooth_proxy/l2cap_channel_common.h"
#include "pw_bluetooth_proxy/l2cap_channel_manager_interface.h"
#include "pw_bluetooth_proxy/l2cap_coc.h"
#include "pw_bluetooth_proxy/l2cap_snapshot.h"
#include "pw_containers/dynamic_map.h"
#include "pw_containers/intrusive_map.h"
#include "pw_function/function.h"
#include "pw_multibuf/simple_allocator.h"
#include "pw_sync/lock_annotations.h"
#include "pw_sync/thread_notification.h"

// This include is not used but a downstream project transitively depends on it.
#include "pw_containers/flat_map.h"

#if PW_BLUETOOTH_PROXY_ASYNC == 0
#include "pw_bluetooth_proxy/internal/l2cap_channel_manager_sync.h"
#else
#include "pw_bluetooth_proxy/internal/l2cap_channel_manager_async.h"
#endif  // PW_BLUETOOTH_PROXY_ASYNC

namespace pw::bluetooth::proxy {

namespace internal {

struct PacketReleaseContext;
class PacketReleaseRegistry;

}  // namespace internal

// `L2capChannelManager` mediates between `ProxyHost` and the L2CAP-based
// channels held by clients of `ProxyHost`, such as L2CAP connection-oriented
// channels, GATT Notify channels, and RFCOMM channels.
//
// ACL packet transmission is subject to data control flow, managed by
// `AclDataChannel`. `L2capChannelManager` handles queueing Tx packets when
// credits are unavailable and sending Tx packets as credits become available,
// dequeueing packets in FIFO order per channel and in round robin fashion
// around channels.
class L2capChannelManager final : public L2capChannelManagerInterface {
 public:
  /// @param[in] allocator - General purpose allocator to use for internal
  /// packet buffers and objects.
  L2capChannelManager(AclDataChannel& acl_data_channel,
                      pw::Allocator& allocator);

  ~L2capChannelManager() override;

  pw::Result<L2capCoc> AcquireL2capCoc(
      multibuf::MultiBufAllocator& rx_multibuf_allocator,
      uint16_t connection_handle,
      ConnectionOrientedChannelConfig rx_config,
      ConnectionOrientedChannelConfig tx_config,
      Function<void(multibuf::MultiBuf&& payload)>&& receive_fn,
      ChannelEventCallback&& event_fn)
      PW_LOCKS_EXCLUDED(links_mutex_, channels_mutex());

  /// @deprecated Use InterceptBasicModeChannel() instead.
  pw::Result<BasicL2capChannel> AcquireBasicL2capChannel(
      multibuf::MultiBufAllocator& rx_multibuf_allocator,
      uint16_t connection_handle,
      uint16_t local_cid,
      uint16_t remote_cid,
      AclTransportType transport,
      OptionalPayloadReceiveCallback&& payload_from_controller_fn,
      OptionalPayloadReceiveCallback&& payload_from_host_fn,
      ChannelEventCallback&& event_fn)
      PW_LOCKS_EXCLUDED(links_mutex_, channels_mutex());

  pw::Result<GattNotifyChannel> AcquireGattNotifyChannel(
      uint16_t connection_handle,
      uint16_t attribute_handle,
      ChannelEventCallback&& event_fn)
      PW_LOCKS_EXCLUDED(links_mutex_, channels_mutex());

  pw::Result<L2capChannel*> CreateSignalingChannel(
      uint16_t connection_handle,
      AclTransportType transport,
      L2capChannel::FromControllerFn&& from_controller_fn,
      L2capChannel::FromHostFn&& from_host_fn);

  // Stop proxying L2CAP packets addressed to `channel` and stop sending L2CAP
  // packets queued in `channel`, if `channel` is currently registered.
  void DeregisterChannel(L2capChannel& channel)
      PW_LOCKS_EXCLUDED(channels_mutex());

  // Deregister and close all channels then propagate `event` to clients.
  void DeregisterAndCloseChannels(L2capChannelEvent event)
      PW_LOCKS_EXCLUDED(links_mutex_, channels_mutex());

  // Get an `H4PacketWithH4` backed by a buffer able to hold `size` bytes of
  // data.
  //
  // Returns PW_STATUS_UNAVAILABLE if a buffer could not be allocated.
  pw::Result<H4PacketWithH4> GetAclH4Packet(uint16_t size);

  // Prevent `H4PacketWithH4` release callbacks from draining channel queues and
  // wait for any in-flight packet release callbacks on other threads to finish.
  void StopPacketRelease();

  // Report that new tx packets have been queued or new tx credits have been
  // received since the last DrainChannelQueuesIfNewTx.
  void ReportNewTxPacketsOrCredits() { impl_.ReportNewTxPacketsOrCredits(); }

  // Send L2CAP packets queued in registered channels. Since this function takes
  // the channels_mutex_ lock, it can't be directly called while handling a
  // received packet on a channel. Instead call ReportPacketsMayBeReadyToSend().
  // Rx processing will then call this function when complete.
  void DrainChannelQueuesIfNewTx() { impl_.DrainChannelQueuesIfNewTx(); }

  // Drain channel queues even if no channel explicitly requested it. Should be
  // used for events triggering queue space at the ACL level.
  void ForceDrainChannelQueues() PW_LOCKS_EXCLUDED(channels_mutex());

  std::optional<LockedL2capChannel> FindChannelByLocalCid(
      uint16_t connection_handle, uint16_t local_cid)
      PW_LOCKS_EXCLUDED(channels_mutex());

  std::optional<LockedL2capChannel> FindChannelByRemoteCid(
      uint16_t connection_handle, uint16_t remote_cid)
      PW_LOCKS_EXCLUDED(channels_mutex());

  L2capChannel* FindChannelByLocalCidLocked(uint16_t connection_handle,
                                            uint16_t local_cid)
      PW_EXCLUSIVE_LOCKS_REQUIRED(channels_mutex());

  L2capChannel* FindChannelByRemoteCidLocked(uint16_t connection_handle,
                                             uint16_t remote_cid)
      PW_EXCLUSIVE_LOCKS_REQUIRED(channels_mutex());

  // Register for notifications of connection and disconnection for a
  // particular L2cap service identified by its PSM.
  void RegisterStatusDelegate(L2capStatusDelegate& delegate);

  // Unregister a service delegate.
  void UnregisterStatusDelegate(L2capStatusDelegate& delegate);

  // Called when a l2cap channel connection successfully made.
  void HandleConnectionComplete(const L2capChannelConnectionInfo& info);

  // Called when a l2cap channel configuration is done.
  void HandleConfigurationChanged(const L2capChannelConfigurationInfo& info);

  // Called when an ACL connection is disconnected.
  void HandleAclDisconnectionComplete(uint16_t connection_handle)
      PW_LOCKS_EXCLUDED(links_mutex_, channels_mutex());

  // Called when an L2CAP channel is disconnected via L2CAP_DISCONNECTION_REQ or
  // L2CAP_DISCONNECTION_RSP.
  //
  // Matching channels are deregistered immediately and closed (with client
  // event delivery and destruction) when `DeliverPendingEvents()` (or ACL
  // disconnection / reset) runs outside ACL and manager locks.
  void HandleDisconnectionComplete(
      const L2capStatusTracker::DisconnectParams& params)
      PW_LOCKS_EXCLUDED(channels_mutex());

  // Deliver any pending connection events and finish deferred channel closes
  // (which may block on active borrows and invoke callbacks).
  void DeliverPendingEvents() PW_LOCKS_EXCLUDED(links_mutex_, channels_mutex());

  // Register a logical link with the L2CAP layer.
  //
  // @returns
  // * @OK: The link was successfully added.
  // * @ALREADY_EXISTS: The link is already registered.
  // * @RESOURCE_EXHAUSTED: There is no memory left to allocate state for the
  // link.
  Status AddConnection(uint16_t connection_handle, AclTransportType transport);

  // Send L2CAP_FLOW_CONTROL_CREDIT_IND to indicate local endpoint `cid` is
  // capable of receiving a number of additional K-frames (`credits`).
  //
  // @returns
  // * @OK: `L2CAP_FLOW_CONTROL_CREDIT_IND` was sent.
  // * @UNAVAILABLE: Send could not be queued due to lack of memory in the
  //   client-provided `multibuf_allocator` (transient error).
  // * @FAILED_PRECONDITION: Channel is not `State::kRunning`.
  Status SendFlowControlCreditInd(
      uint16_t connection_handle,
      uint16_t channel_id,
      uint16_t credits,
      multibuf::MultiBufAllocator& multibuf_allocator);

  // Returns the max ACL payload size if the Read Buffer Size command complete
  // event was received.
  std::optional<uint16_t> MaxDataPacketLengthForTransport(
      AclTransportType transport) const;

  // Returns the max L2CAP payload size if the Read Buffer Size command complete
  // event was received.
  Result<uint16_t> MaxL2capPayloadSize(AclTransportType transport) const;

#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  /// Registers a callback for receiving incremental L2CAP state updates.
  ///
  /// @note Must be called during initialization before packet traffic is
  /// processed, and the callback must not be modified or cleared after that.
  void RegisterStateUpdateCallback(L2capStateUpdateCallback&& callback)
      PW_LOCKS_EXCLUDED(links_mutex_, channels_mutex());

  /// Restores L2CAP state from a previously saved snapshot.
  ///
  /// @note Must be called during initialization before packet traffic is
  /// processed, and after RecoverAclFromSnapshot().
  ///
  /// @note The caller must ensure that the @p snapshot object remains
  /// valid and in scope until CompleteRecovery() returns.
  Status RecoverFromSnapshot(const L2capSnapshot* snapshot)
      PW_LOCKS_EXCLUDED(links_mutex_, channels_mutex());

  /// Completes L2CAP offload recovery and clears the stored snapshot state.
  ///
  /// @note Must be called at the end of the recovery window before packet
  /// traffic is processed, after all active L2CAP channels have been
  /// re-acquired.
  void CompleteRecovery() PW_LOCKS_EXCLUDED(links_mutex_, channels_mutex());

  /// Invokes signaling state update callback if registered.
  void NotifySignalingStateUpdate(uint16_t connection_handle,
                                  AclTransportType transport,
                                  uint8_t next_identifier) const;

  /// Invokes channel state update callback if registered.
  void NotifyChannelStateUpdate(const L2capChannel& channel) const;
#else
  void NotifySignalingStateUpdate(
      [[maybe_unused]] uint16_t connection_handle,
      [[maybe_unused]] AclTransportType transport,
      [[maybe_unused]] uint8_t next_identifier) const {}
  void NotifyChannelStateUpdate(
      [[maybe_unused]] const L2capChannel& channel) const {}
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY

  constexpr internal::L2capChannelManagerImpl& impl() { return impl_; }
  constexpr const internal::L2capChannelManagerImpl& impl() const {
    return impl_;
  }

 private:
  internal::PacketReleaseContext* AcquirePacketReleaseContext(
      Allocator& allocator);
  void StopPacketReleaseDrain();
  void InvalidatePacketReleaseContext();

  using L2capChannelMap = internal::L2capChannelManagerImpl::L2capChannelMap;
  using L2capChannelRefMap =
      internal::L2capChannelManagerImpl::L2capChannelRefMap;
  using L2capChannelIterator =
      internal::L2capChannelManagerImpl::L2capChannelIterator;
  using L2capChannelNode = internal::L2capChannelManagerImpl::L2capChannelNode;
  using L2capChannelNodeSet =
      IntrusiveMap<const L2capChannelNode*, L2capChannelNode>;

  static L2capChannelNodeSet MakeChannelNodeSet() {
    return L2capChannelNodeSet(
        std::less<>(), [](const L2capChannelNode& node) { return &node; });
  }

  static void InsertNode(L2capChannelNodeSet& set,
                         UniquePtr<L2capChannelNode>&& node);

  UniquePtr<L2capChannelNode> TakeNode(L2capChannelNodeSet& set,
                                       L2capChannelNode& node);

  void CloseAndDestroyNodes(L2capChannelNodeSet& nodes)
      PW_LOCKS_EXCLUDED(links_mutex_, channels_mutex());

  static constexpr internal::Mutex& channels_mutex()
      PW_LOCK_RETURNED(internal::L2capChannelManagerImpl::channels_mutex()) {
    return internal::L2capChannelManagerImpl::channels_mutex();
  }

  // Circularly advance `it`, wrapping around to front if `it` reaches the
  // end.
  void Advance(L2capChannelIterator& it)
      PW_EXCLUSIVE_LOCKS_REQUIRED(channels_mutex());

  // Constructs a new `L2capChannelNode`.
  //
  // @returns
  // * A `UniquePtr` to the newly created channel node on success.
  // * @RESOURCE_EXHAUSTED: Node allocation failed.
  template <typename... Args>
  Result<UniquePtr<L2capChannelNode>> CreateChannel(uint32_t key,
                                                    Args&&... args);

  // Start proxying L2CAP packets addressed to `channel` arriving from
  // the controller and allow `channel` to send & queue Tx L2CAP packets.
  //
  // @returns
  // * @OK: Channel was registered.
  // * @ALREADY_EXISTS: An active channel with the same connection handle, local
  //                    CID, or remote CID is already registered.
  Status RegisterChannel(UniquePtr<L2capChannelNode>&& node)
      PW_LOCKS_EXCLUDED(channels_mutex());

  // RegisterChannel with channels_mutex_ already acquired.
  //
  // @returns
  // * @OK: Channel was registered.
  // * @ALREADY_EXISTS: An active channel with the same connection handle, local
  // CID, or remote CID is already registered.
  Status RegisterChannelLocked(UniquePtr<L2capChannelNode>&& node)
      PW_EXCLUSIVE_LOCKS_REQUIRED(channels_mutex());

  // Stop proxying L2CAP packets addressed to `channel` and stop sending L2CAP
  // packets queued in `channel`, if `channel` is currently registered. Returns
  // the extracted channel node, transferring ownership of the channel to the
  // caller. Emits `L2capChannelRemoved` unless `notify_state_update` is false.
  UniquePtr<L2capChannelNode> DeregisterChannelLocked(
      L2capChannel& channel, bool notify_state_update = true)
      PW_EXCLUSIVE_LOCKS_REQUIRED(channels_mutex());

  // Delete a channel, which must be deregister and closed before calling.
  void DeleteChannelLocked(L2capChannel& channel)
      PW_EXCLUSIVE_LOCKS_REQUIRED(channels_mutex());

  void ResetLogicalLinksLocked() PW_EXCLUSIVE_LOCKS_REQUIRED(links_mutex_);

  // L2capChannelManagerInterface override:
  Result<UniquePtr<ChannelProxy>> DoInterceptBasicModeChannel(
      BasicModeChannelConfig config,
      BufferReceiveFunction&& payload_from_controller_fn,
      BufferReceiveFunction&& payload_from_host_fn,
      ChannelEventCallback&& event_fn) override
      PW_LOCKS_EXCLUDED(links_mutex_, channels_mutex());
  Result<UniquePtr<ChannelProxy>> DoInterceptCreditBasedFlowControlChannel(
      ConnectionHandle connection_handle,
      ConnectionOrientedChannelConfig rx_config,
      ConnectionOrientedChannelConfig tx_config,
      MultiBufReceiveFunction&& receive_fn,
      ChannelEventCallback&& event_fn) override
      PW_LOCKS_EXCLUDED(links_mutex_, channels_mutex());

  // Reference to the ACL data channel owned by the proxy.
  AclDataChannel& acl_data_channel_;

  // Active L2CAP channels mapped by local CID (owns nodes).
  L2capChannelMap channels_by_local_cid_ PW_GUARDED_BY(channels_mutex());

  // Secondary L2CAP channel lookup mapped by remote CID (non-owning).
  L2capChannelRefMap channels_by_remote_cid_ PW_GUARDED_BY(channels_mutex());

  // Channels disconnected via L2CAP signaling whose Close() and destruction are
  // deferred until DeliverPendingEvents() (outside ACL and manager locks).
  L2capChannelNodeSet pending_close_channels_ PW_GUARDED_BY(channels_mutex()) =
      MakeChannelNodeSet();

  Allocator& allocator_;

  // Implementation-specific details that may vary between sync and async modes.
  friend class internal::L2capChannelManagerImpl;
  friend class internal::PacketReleaseRegistry;
  internal::L2capChannelManagerImpl impl_;

  // Channel connection status tracker and delegate holder.
  L2capStatusTracker status_tracker_;

  // A separate links mutex is required so that the channels owned by the links
  // can be destroyed without deadlock.
  mutable internal::Mutex links_mutex_ PW_ACQUIRED_BEFORE(channels_mutex());
  DynamicMap<uint16_t, internal::L2capLogicalLink> logical_links_
      PW_GUARDED_BY(links_mutex_);

  std::array<std::byte, PW_BLUETOOTH_PROXY_MULTIBUF_ALLOCATOR_SIZE>
      allocator_buffer_;
  multibuf::SimpleAllocator multibuf_allocator_{allocator_buffer_,
                                                impl_.allocator()};

  // Guarded by `PacketReleaseRegistry::mutex_` in `l2cap_channel_manager.cc`.
  bool packet_release_stopped_ = false;

#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  // If a snapshot is stored, applies snapshot state to a credit-based flow
  // control channel. Returns `Status::Cancelled()` if an SDU or ACL frame
  // transfer was in progress when the snapshot was captured. Updates RX and TX
  // credit balances in `rx_config` and `tx_config` if credit snapshot updates
  // are enabled.
  Status RecoverCreditBasedFlowControlChannel(
      ConnectionHandle connection_handle,
      ConnectionOrientedChannelConfig& rx_config,
      ConnectionOrientedChannelConfig& tx_config)
      PW_EXCLUSIVE_LOCKS_REQUIRED(links_mutex_)
          PW_LOCKS_EXCLUDED(channels_mutex());

  // If a snapshot is stored, applies snapshot state to a basic mode channel.
  // Returns `Status::Cancelled()` if data loss occurred (e.g. an ACL frame
  // recombination was in progress when the snapshot was captured, or queued
  // ACL packets were dropped) and the snapshotted channel does not allow data
  // loss.
  Status RecoverBasicModeChannel(ConnectionHandle connection_handle,
                                 uint16_t local_cid,
                                 uint16_t remote_cid)
      PW_EXCLUSIVE_LOCKS_REQUIRED(links_mutex_)
          PW_LOCKS_EXCLUDED(channels_mutex());

  // Creates and registers a silent credit-based flow control channel to absorb
  // peer traffic.
  void CreateSilentCreditBasedFlowControlChannel(
      ConnectionHandle connection_handle,
      const ConnectionOrientedChannelConfig& rx_config,
      const ConnectionOrientedChannelConfig& tx_config)
      PW_LOCKS_EXCLUDED(channels_mutex());

  // Creates and registers a silent basic mode channel to absorb peer traffic.
  void CreateSilentBasicChannel(ConnectionHandle connection_handle,
                                uint16_t local_cid,
                                uint16_t remote_cid,
                                AclTransportType transport)
      PW_LOCKS_EXCLUDED(channels_mutex());

  // Registered state update callback for offload recovery persistence. This
  // must only be modified during initialization before packet traffic is
  // processed. This allows it to be safely invoked without acquiring any locks.
  L2capStateUpdateCallback state_update_callback_;

  // Saved snapshot for offload recovery persistence. Recovery is active if this
  // pointer is non-null.
  const L2capSnapshot* restored_snapshot_ PW_GUARDED_BY(channels_mutex()){
      nullptr};
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
};

}  // namespace pw::bluetooth::proxy
