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

#include "pw_bluetooth_proxy/internal/l2cap_channel_manager.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <optional>

#include "pw_assert/check.h"
#include "pw_bluetooth_proxy/internal/acl_data_channel.h"
#include "pw_bluetooth_proxy/internal/channel_proxy_impl.h"
#include "pw_bluetooth_proxy/internal/l2cap_signaling_channel.h"
#include "pw_bluetooth_proxy/internal/logical_transport.h"
#include "pw_bluetooth_proxy/l2cap_snapshot.h"
#include "pw_containers/algorithm.h"
#include "pw_containers/flat_map.h"
#include "pw_log/log.h"
#include "pw_status/status.h"
#include "pw_status/try.h"
#include "pw_sync/lock_annotations.h"
#include "pw_sync/mutex.h"
#include "pw_sync/thread_notification.h"
#include "pw_thread/id.h"

namespace pw::bluetooth::proxy {

namespace {

// Cast subset SourceVariant to a superset TargerVariant.
template <typename TargetVariant, typename SourceVariant>
TargetVariant variant_cast(SourceVariant&& source) {
  return std::visit(
      [](auto&& arg) -> TargetVariant {
        return TargetVariant(std::forward<decltype(arg)>(arg));
      },
      std::forward<SourceVariant>(source));
}

// Core Spec v7.0, Vol 3, Part A, Section 2.1 (Tables 2.1 and 2.3): CID 0x0000
// is the null identifier and CIDs 0x0001..0x003F are fixed channels;
// dynamically allocated CIDs begin at 0x0040 (0x0040..0xFFFF on ACL-U,
// 0x0040..0x007F on LE-U). Per Section 4.6, disconnection must not be initiated
// if the source CID identifies a fixed channel, and per Section 6.2.1, fixed
// channel CIDs can never be terminated.
bool IsFixedChannel(uint16_t channel_id) { return channel_id < 0x40; }

struct ActiveRelease {
  thread::Id thread_id{};
  ActiveRelease* prev = nullptr;
  ActiveRelease* next = nullptr;
};

}  // namespace

namespace internal {

struct PacketReleaseContext {
  L2capChannelManager* manager = nullptr;
  Allocator* allocator = nullptr;
  size_t outstanding_packets = 0;
  ActiveRelease* active_releases = nullptr;
  sync::ThreadNotification* destroy_notification = nullptr;
  bool drain_enabled = false;
  bool alive = false;
};

class PacketReleaseRegistry {
 public:
  PacketReleaseContext* AcquireContext(L2capChannelManager* manager,
                                       Allocator& allocator)
      PW_LOCKS_EXCLUDED(mutex_) {
    std::lock_guard lock(mutex_);
    for (PacketReleaseContext& context : contexts_) {
      if (context.alive && context.manager == manager) {
        ++context.outstanding_packets;
        return &context;
      }
    }
    for (PacketReleaseContext& context : contexts_) {
      if (IsContextSlotFree(context)) {
        context.manager = manager;
        context.allocator = &allocator;
        context.outstanding_packets = 1;
        context.active_releases = nullptr;
        context.destroy_notification = nullptr;
        context.drain_enabled = !manager->packet_release_stopped_;
        context.alive = true;
        return &context;
      }
    }
    return nullptr;
  }

  void StopDrain(L2capChannelManager* manager) PW_LOCKS_EXCLUDED(mutex_) {
    std::lock_guard lock(mutex_);
    manager->packet_release_stopped_ = true;
    for (PacketReleaseContext& context : contexts_) {
      if (context.alive && context.manager == manager) {
        context.drain_enabled = false;
        WaitForActiveReleases(context);
        return;
      }
    }
  }

  void InvalidateContext(L2capChannelManager* manager)
      PW_LOCKS_EXCLUDED(mutex_) {
    std::lock_guard lock(mutex_);
    manager->packet_release_stopped_ = true;
    for (PacketReleaseContext& context : contexts_) {
      if (context.alive && context.manager == manager) {
        context.drain_enabled = false;
        WaitForActiveReleases(context);
        context.alive = false;
        context.manager = nullptr;
        ReclaimContextSlotIfUnused(context);
        return;
      }
    }
  }

  void ReleasePacketBuffer(PacketReleaseContext* context, const uint8_t* buffer)
      PW_LOCKS_EXCLUDED(mutex_) {
    ActiveRelease active_release{this_thread::get_id()};
    Allocator* allocator = nullptr;
    L2capChannelManager* manager_to_drain = nullptr;
    {
      std::lock_guard lock(mutex_);
      allocator = context->allocator;
      PW_DCHECK(allocator != nullptr);
      PW_DCHECK_UINT_GT(context->outstanding_packets, 0);
      active_release.next = context->active_releases;
      if (active_release.next != nullptr) {
        active_release.next->prev = &active_release;
      }
      context->active_releases = &active_release;
      if (context->drain_enabled) {
        PW_DCHECK(context->alive);
        manager_to_drain = context->manager;
      }
    }

    // This const_cast is needed to avoid changing the function signature and
    // breaking downstream users.
    allocator->Deallocate(const_cast<uint8_t*>(buffer));
    // TODO: https://pwbug.dev/421249712 - Only report if we were previously out
    // of buffers.
    if (manager_to_drain != nullptr) {
      manager_to_drain->ForceDrainChannelQueues();
    }

    {
      std::lock_guard lock(mutex_);
      PW_DCHECK_UINT_GT(context->outstanding_packets, 0);
      --context->outstanding_packets;
      if (active_release.prev != nullptr) {
        active_release.prev->next = active_release.next;
      } else {
        context->active_releases = active_release.next;
      }
      if (active_release.next != nullptr) {
        active_release.next->prev = active_release.prev;
      }
      if (context->destroy_notification != nullptr) {
        context->destroy_notification->release();
      }
      ReclaimContextSlotIfUnused(*context);
    }
  }

 private:
  static constexpr size_t kMaxPacketReleaseContexts = 32;

  bool IsContextSlotFree(const PacketReleaseContext& context)
      PW_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
    return context.allocator == nullptr;
  }

  void ReclaimContextSlotIfUnused(PacketReleaseContext& context)
      PW_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
    if (!context.alive && context.outstanding_packets == 0 &&
        context.active_releases == nullptr &&
        context.destroy_notification == nullptr) {
      context = PacketReleaseContext{};
    }
  }

  bool HasActiveReleaseOnOtherThread(const PacketReleaseContext& context)
      PW_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
    const thread::Id current_thread = this_thread::get_id();
    for (const ActiveRelease* release = context.active_releases;
         release != nullptr;
         release = release->next) {
      if (release->thread_id != current_thread) {
        return true;
      }
    }
    return false;
  }

  void WaitForActiveReleases(PacketReleaseContext& context)
      PW_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
    if (!HasActiveReleaseOnOtherThread(context)) {
      return;
    }
    PW_DCHECK(context.destroy_notification == nullptr);
    sync::ThreadNotification destroy_notification;
    context.destroy_notification = &destroy_notification;
    while (HasActiveReleaseOnOtherThread(context)) {
      mutex_.unlock();
      destroy_notification.acquire();
      mutex_.lock();
    }
    context.destroy_notification = nullptr;
  }

  sync::Mutex mutex_;
  std::array<PacketReleaseContext, kMaxPacketReleaseContexts> contexts_
      PW_GUARDED_BY(mutex_){};
};

namespace {

PacketReleaseRegistry packet_release_registry;

}  // namespace

}  // namespace internal

internal::PacketReleaseContext*
L2capChannelManager::AcquirePacketReleaseContext(Allocator& allocator) {
  return internal::packet_release_registry.AcquireContext(this, allocator);
}

void L2capChannelManager::StopPacketReleaseDrain() {
  internal::packet_release_registry.StopDrain(this);
}

void L2capChannelManager::InvalidatePacketReleaseContext() {
  internal::packet_release_registry.InvalidateContext(this);
}

internal::Mutex internal::L2capChannelManagerImpl::channels_mutex_;

L2capChannelManager::~L2capChannelManager() {
  InvalidatePacketReleaseContext();
#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  state_update_callback_ = nullptr;
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  std::lock_guard lock(links_mutex_);
  ResetLogicalLinksLocked();
}

Result<L2capCoc> L2capChannelManager::AcquireL2capCoc(
    multibuf::MultiBufAllocator& rx_multibuf_allocator,
    uint16_t connection_handle,
    ConnectionOrientedChannelConfig rx_config,
    ConnectionOrientedChannelConfig tx_config,
    Function<void(multibuf::MultiBuf&& payload)>&& receive_fn,
    ChannelEventCallback&& event_fn) {
  std::lock_guard links_lock(links_mutex_);

#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  Status recovery_status = RecoverCreditBasedFlowControlChannel(
      ConnectionHandle{connection_handle}, rx_config, tx_config);
  if (recovery_status == Status::Cancelled()) {
    CreateSilentCreditBasedFlowControlChannel(
        ConnectionHandle{connection_handle}, rx_config, tx_config);
    return recovery_status;
  }
  if (!recovery_status.ok()) {
    return recovery_status;
  }
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY

  auto link_iter = logical_links_.find(connection_handle);
  if (link_iter == logical_links_.end()) {
    PW_LOG_WARN("Attempt to create L2capCoc for non-existent connection: %#x",
                connection_handle);
    return Status::InvalidArgument();
  }
  if (!acl_data_channel_.HasAclConnection(connection_handle)) {
    return Status::Unavailable();
  }

  if (!L2capChannel::AreValidParameters(connection_handle,
                                        /*local_cid=*/rx_config.cid,
                                        /*remote_cid=*/tx_config.cid)) {
    return Status::InvalidArgument();
  }

  uint32_t key = L2capChannel::MakeKey(connection_handle, rx_config.cid);

  PW_TRY_ASSIGN(UniquePtr<L2capChannelNode> channel_node,
                CreateChannel(key,
                              &rx_multibuf_allocator,
                              connection_handle,
                              AclTransportType::kLe,
                              rx_config.cid,
                              tx_config.cid,
                              std::move(event_fn),
                              rx_config.allow_data_loss));

  PW_TRY(channel_node->mapped().InitCreditBasedFlowControl(
      rx_config, tx_config, std::move(receive_fn)));

  L2capCoc client_channel(channel_node->mapped(), tx_config.mtu);
  PW_TRY(client_channel.Init());

  PW_TRY(RegisterChannel(std::move(channel_node)));

  client_channel.Start();

  return client_channel;
}

Result<BasicL2capChannel> L2capChannelManager::AcquireBasicL2capChannel(
    multibuf::MultiBufAllocator& rx_multibuf_allocator,
    uint16_t connection_handle,
    uint16_t local_cid,
    uint16_t remote_cid,
    AclTransportType transport,
    OptionalPayloadReceiveCallback&& payload_from_controller_fn,
    OptionalPayloadReceiveCallback&& payload_from_host_fn,
    ChannelEventCallback&& event_fn) {
  std::lock_guard links_lock(links_mutex_);

#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  Status recovery_status = RecoverBasicModeChannel(
      ConnectionHandle{connection_handle}, local_cid, remote_cid);
  if (recovery_status == Status::Cancelled()) {
    CreateSilentBasicChannel(
        ConnectionHandle{connection_handle}, local_cid, remote_cid, transport);
    return recovery_status;
  }
  if (!recovery_status.ok()) {
    return recovery_status;
  }
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY

  auto link_iter = logical_links_.find(connection_handle);
  if (link_iter == logical_links_.end()) {
    PW_LOG_WARN(
        "Attempt to create BasicL2capChannel for non-existent connection: %#x",
        connection_handle);
    return Status::InvalidArgument();
  }
  if (!acl_data_channel_.HasAclConnection(connection_handle)) {
    return Status::Unavailable();
  }
  if (!L2capChannel::AreValidParameters(
          connection_handle, local_cid, remote_cid)) {
    return Status::InvalidArgument();
  }

  uint32_t key = L2capChannel::MakeKey(connection_handle, local_cid);

  PW_TRY_ASSIGN(UniquePtr<L2capChannelNode> channel_node,
                CreateChannel(key,
                              &rx_multibuf_allocator,
                              connection_handle,
                              transport,
                              local_cid,
                              remote_cid,
                              std::move(event_fn)));

  PW_TRY(channel_node->mapped().InitBasic(std::move(payload_from_controller_fn),
                                          std::move(payload_from_host_fn)));

  BasicL2capChannel client_channel(channel_node->mapped());
  PW_TRY(client_channel.Init());

  PW_TRY(RegisterChannel(std::move(channel_node)));

  client_channel.Start();

  return client_channel;
}

Result<GattNotifyChannel> L2capChannelManager::AcquireGattNotifyChannel(
    uint16_t connection_handle,
    uint16_t attribute_handle,
    ChannelEventCallback&& event_fn) {
  std::lock_guard links_lock(links_mutex_);
  auto link_iter = logical_links_.find(connection_handle);
  if (link_iter == logical_links_.end()) {
    PW_LOG_WARN(
        "Attempt to create GattNotifyChannel for non-existent connection: %#x",
        connection_handle);
    return Status::InvalidArgument();
  }
  if (!acl_data_channel_.HasAclConnection(connection_handle)) {
    return Status::Unavailable();
  }
  if (!L2capChannel::AreValidParameters(
          connection_handle,
          static_cast<uint16_t>(emboss::L2capFixedCid::LE_U_ATTRIBUTE_PROTOCOL),
          static_cast<uint16_t>(
              emboss::L2capFixedCid::LE_U_ATTRIBUTE_PROTOCOL))) {
    return Status::InvalidArgument();
  }

  uint16_t local_cid =
      static_cast<uint16_t>(emboss::L2capFixedCid::LE_U_ATTRIBUTE_PROTOCOL);
  uint16_t remote_cid =
      static_cast<uint16_t>(emboss::L2capFixedCid::LE_U_ATTRIBUTE_PROTOCOL);
  uint32_t key = L2capChannel::MakeKey(connection_handle, local_cid);

  PW_TRY_ASSIGN(UniquePtr<L2capChannelNode> channel_node,
                CreateChannel(key,
                              /*rx_multibuf_allocator=*/nullptr,
                              connection_handle,
                              AclTransportType::kLe,
                              local_cid,
                              remote_cid,
                              std::move(event_fn)));

  PW_TRY(channel_node->mapped().InitGattNotify(attribute_handle));

  GattNotifyChannel client_channel(channel_node->mapped(), attribute_handle);
  PW_TRY(client_channel.Init());

  PW_TRY(RegisterChannel(std::move(channel_node)));

  client_channel.Start();

  return client_channel;
}

Result<L2capChannel*> L2capChannelManager::CreateSignalingChannel(
    uint16_t connection_handle,
    AclTransportType transport,
    L2capChannel::FromControllerFn&& from_controller_fn,
    L2capChannel::FromHostFn&& from_host_fn) {
  uint16_t local_cid =
      (transport == AclTransportType::kBrEdr)
          ? static_cast<uint16_t>(emboss::L2capFixedCid::ACL_U_SIGNALING)
          : static_cast<uint16_t>(emboss::L2capFixedCid::LE_U_SIGNALING);
  uint32_t key = L2capChannel::MakeKey(connection_handle, local_cid);

  PW_TRY_ASSIGN(UniquePtr<L2capChannelNode> channel_node,
                CreateChannel(key,
                              /*rx_multibuf_allocator=*/nullptr,
                              connection_handle,
                              transport,
                              local_cid,
                              local_cid,
                              /*event_fn=*/nullptr));

  PW_TRY(channel_node->mapped().InitBasic(std::move(from_controller_fn),
                                          std::move(from_host_fn)));

  L2capChannel& channel = channel_node->mapped();

  PW_TRY(RegisterChannel(std::move(channel_node)));

  channel.Start();

  return &channel;
}

template <typename... Args>
Result<UniquePtr<L2capChannelManager::L2capChannelNode>>
L2capChannelManager::CreateChannel(uint32_t key, Args&&... args) {
  auto node = allocator_.MakeUnique<L2capChannelManager::L2capChannelNode>(
      key, *this, std::forward<Args>(args)...);
  if (node == nullptr) {
    return Status::ResourceExhausted();
  }
  return node;
}

Status L2capChannelManager::RegisterChannel(
    UniquePtr<L2capChannelNode>&& node) {
  std::lock_guard lock(channels_mutex());
  return RegisterChannelLocked(std::move(node));
}

Status L2capChannelManager::RegisterChannelLocked(
    UniquePtr<L2capChannelNode>&& node) {
  UniquePtr<L2capChannelNode> taken_node = std::move(node);

  L2capChannel& channel = taken_node->mapped();
  uint32_t local_key =
      L2capChannel::MakeKey(channel.connection_handle(), channel.local_cid());
  uint32_t remote_key =
      L2capChannel::MakeKey(channel.connection_handle(), channel.remote_cid());

  auto local_it = channels_by_local_cid_.find(local_key);
  L2capChannel* existing_local =
      local_it != channels_by_local_cid_.end() ? &local_it->second : nullptr;
  auto remote_it = channels_by_remote_cid_.find(remote_key);
  L2capChannel* existing_remote =
      remote_it != channels_by_remote_cid_.end() ? remote_it->second : nullptr;

  // Not `IsClosed()`: replacing a closed channel whose callback is still
  // running would destroy it here and wait for that callback, which deadlocks
  // if the callback is the one registering this channel.
  if ((existing_local != nullptr && !existing_local->IsStale()) ||
      (existing_remote != nullptr && !existing_remote->IsStale())) {
    PW_LOG_WARN(
        "Attempt to register channel that matches an existing channel: %#x "
        "(local CID: %#x, remote CID: %#x)",
        channel.connection_handle(),
        channel.local_cid(),
        channel.remote_cid());
    return Status::AlreadyExists();
  }

  if (existing_local != nullptr) {
    if (existing_remote == existing_local) {
      existing_remote = nullptr;
    }
    auto deregistered_node = DeregisterChannelLocked(*existing_local);
    deregistered_node->mapped().Close();
  }

  if (existing_remote != nullptr) {
    auto deregistered_node = DeregisterChannelLocked(*existing_remote);
    deregistered_node->mapped().Close();
  }

  auto remote_result =
      channels_by_remote_cid_.try_emplace(remote_key, &channel);
  if (!remote_result.has_value()) {
    return Status::ResourceExhausted();
  }
  PW_CHECK(remote_result->second);

  auto local_result = channels_by_local_cid_.insert(std::move(taken_node));
  PW_CHECK(local_result.inserted);

  impl_.OnRegister();
#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  bool restored_from_snapshot = false;
  if (restored_snapshot_ != nullptr) {
    for (const L2capChannelSnapshot& channel_snap :
         restored_snapshot_->l2cap_channels) {
      if (channel_snap.MatchesKey(channel.connection_handle(),
                                  channel.local_cid())) {
        restored_from_snapshot = true;
        break;
      }
    }
  }
  if (!channel.IsSignalingChannel() && !restored_from_snapshot &&
      state_update_callback_) {
    state_update_callback_(channel.CaptureSnapshot());
  }
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  return OkStatus();
}

void L2capChannelManager::DeregisterChannel(L2capChannel& channel) {
  std::lock_guard lock(channels_mutex());
  (void)DeregisterChannelLocked(channel);
}

UniquePtr<L2capChannelManager::L2capChannelNode>
L2capChannelManager::DeregisterChannelLocked(
    L2capChannel& channel, [[maybe_unused]] bool notify_state_update) {
  impl_.OnDeregister(channel);

#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  if (notify_state_update && state_update_callback_ &&
      !channel.IsSignalingChannel()) {
    state_update_callback_(L2capChannelRemoved{
        .connection_handle = channel.connection_handle(),
        .local_cid = channel.local_cid(),
    });
  }
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY

  uint32_t local_key =
      L2capChannel::MakeKey(channel.connection_handle(), channel.local_cid());
  uint32_t remote_key =
      L2capChannel::MakeKey(channel.connection_handle(), channel.remote_cid());

  auto node = channels_by_local_cid_.take(local_key);
  channels_by_remote_cid_.erase(remote_key);

  impl_.OnDeletion();

  return node;
}

void L2capChannelManager::InsertNode(L2capChannelNodeSet& set,
                                     UniquePtr<L2capChannelNode>&& node) {
  PW_CHECK(set.insert(*node.Release()).second);
}

UniquePtr<L2capChannelManager::L2capChannelNode> L2capChannelManager::TakeNode(
    L2capChannelNodeSet& set, L2capChannelNode& node) {
  // `IntrusiveMap::erase()` only unlinks `node` without destructing it, so it
  // is safe to re-wrap in a `UniquePtr` allocated from `allocator_`.
  set.erase(node);
  return UniquePtr<L2capChannelNode>(&node, allocator_);
}

void L2capChannelManager::CloseAndDestroyNodes(L2capChannelNodeSet& nodes) {
  while (!nodes.empty()) {
    UniquePtr<L2capChannelNode> node = TakeNode(nodes, *nodes.begin());
    node->mapped().Close();
  }
}

void L2capChannelManager::DeregisterAndCloseChannels(L2capChannelEvent event) {
  L2capChannelMap channels_to_close(impl_.allocator());
  // Channels already deregistered by a signaling disconnect whose deferred
  // `Close()` and destruction have not run yet; moved out under the lock and
  // kept separate from `channels_to_close` because a CID can be reacquired and
  // disconnected again before `DeliverPendingEvents()` drains.
  L2capChannelNodeSet pending_to_finish = MakeChannelNodeSet();
  {
    std::lock_guard links_lock(links_mutex_);
    ResetLogicalLinksLocked();
    std::lock_guard channels_lock(channels_mutex());
    while (!channels_by_local_cid_.empty()) {
      L2capChannel& channel = channels_by_local_cid_.begin()->second;
      // Skip removal updates, since reset emits `ProxyHostReset` instead and
      // teardown keeps the snapshot.
      auto node =
          DeregisterChannelLocked(channel, /*notify_state_update=*/false);
      channels_to_close.insert(std::move(node));
    }
    pending_to_finish.swap(pending_close_channels_);
  }
  // Close pending-close channels before active ones so earlier-disconnected
  // channels finish before `channels_to_close` runs (e.g., a superseded channel
  // on the same CID, or a pending RFCOMM link before `kReset` drains the rest).
  CloseAndDestroyNodes(pending_to_finish);
  for (auto& [key, channel] : channels_to_close) {
    channel.Close(event);
  }
}

Result<H4PacketWithH4> L2capChannelManager::GetAclH4Packet(uint16_t size) {
  // Use Allocate instead of New to avoid tracking the size, which would either
  // be a breaking change to H4PacketWithH4 or not fit in Function's default
  // capture size of 1 pointer.
  void* allocation =
      impl_.allocator().Allocate(allocator::Layout(size, alignof(uint8_t)));
  if (allocation == nullptr) {
    PW_LOG_WARN("Could not allocate H4 buffer of size %hu", size);
    return Status::Unavailable();
  }
  internal::PacketReleaseContext* context =
      AcquirePacketReleaseContext(impl_.allocator());
  if (context == nullptr) {
    impl_.allocator().Deallocate(allocation);
    PW_LOG_WARN("Could not acquire H4 packet release context");
    return Status::Unavailable();
  }
  span<uint8_t> h4_buff(static_cast<uint8_t*>(allocation), size);

  H4PacketWithH4 h4_packet(
      h4_buff,
      /*release_fn=*/[context](const uint8_t* buffer) {
        internal::packet_release_registry.ReleasePacketBuffer(context, buffer);
      });
  h4_packet.SetH4Type(emboss::H4PacketType::ACL_DATA);
  std::memset(h4_packet.GetHciSpan().data(),
              0,
              emboss::AclDataFrameHeader::IntrinsicSizeInBytes());

  return h4_packet;
}

void L2capChannelManager::StopPacketRelease() { StopPacketReleaseDrain(); }

void L2capChannelManager::ForceDrainChannelQueues() {
  ReportNewTxPacketsOrCredits();
  DrainChannelQueuesIfNewTx();
}

std::optional<LockedL2capChannel> L2capChannelManager::FindChannelByLocalCid(
    uint16_t connection_handle, uint16_t local_cid) PW_NO_LOCK_SAFETY_ANALYSIS {
  // Lock annotations don't work with unique_lock
  std::unique_lock lock(channels_mutex());
  L2capChannel* channel =
      FindChannelByLocalCidLocked(connection_handle, local_cid);
  if (!channel) {
    return std::nullopt;
  }
  return LockedL2capChannel(*channel, std::move(lock));
}

std::optional<LockedL2capChannel> L2capChannelManager::FindChannelByRemoteCid(
    uint16_t connection_handle,
    uint16_t remote_cid) PW_NO_LOCK_SAFETY_ANALYSIS {
  // Lock annotations don't work with unique_lock
  std::unique_lock lock(channels_mutex());
  L2capChannel* channel =
      FindChannelByRemoteCidLocked(connection_handle, remote_cid);
  if (!channel) {
    return std::nullopt;
  }
  return LockedL2capChannel(*channel, std::move(lock));
}

L2capChannel* L2capChannelManager::FindChannelByLocalCidLocked(
    uint16_t connection_handle, uint16_t local_cid) PW_NO_LOCK_SAFETY_ANALYSIS {
  uint32_t key = L2capChannel::MakeKey(connection_handle, local_cid);
  auto it = channels_by_local_cid_.find(key);
  if (it == channels_by_local_cid_.end() || it->second.IsClosed()) {
    return nullptr;
  }
  return &it->second;
}

L2capChannel* L2capChannelManager::FindChannelByRemoteCidLocked(
    uint16_t connection_handle,
    uint16_t remote_cid) PW_NO_LOCK_SAFETY_ANALYSIS {
  uint32_t key = L2capChannel::MakeKey(connection_handle, remote_cid);
  auto it = channels_by_remote_cid_.find(key);
  if (it == channels_by_remote_cid_.end() || it->second->IsClosed()) {
    return nullptr;
  }
  return it->second;
}

void L2capChannelManager::Advance(L2capChannelIterator& it) {
  if (++it == channels_by_local_cid_.end()) {
    it = channels_by_local_cid_.begin();
  }
}

void L2capChannelManager::RegisterStatusDelegate(
    L2capStatusDelegate& delegate) {
  status_tracker_.RegisterDelegate(delegate);
}

void L2capChannelManager::UnregisterStatusDelegate(
    L2capStatusDelegate& delegate) {
  status_tracker_.UnregisterDelegate(delegate);
}

void L2capChannelManager::HandleConnectionComplete(
    const L2capChannelConnectionInfo& info) {
  status_tracker_.HandleConnectionComplete(info);
}

void L2capChannelManager::HandleConfigurationChanged(
    const L2capChannelConfigurationInfo& info) {
  status_tracker_.HandleConfigurationChanged(info);
}

void L2capChannelManager::HandleAclDisconnectionComplete(
    uint16_t connection_handle) {
  PW_LOG_INFO(
      "btproxy: L2capChannelManager::HandleAclDisconnectionComplete - "
      "connection_handle: %u",
      connection_handle);
  L2capChannelMap channels_to_close(impl_.allocator());
  // Channels already deregistered by a signaling disconnect on this ACL link
  // whose deferred `Close()` and destruction have not run yet; moved out under
  // the lock so they are closed outside it. Kept separate from
  // `channels_to_close` because a CID can be reacquired and disconnected again
  // before `DeliverPendingEvents()` drains.
  L2capChannelNodeSet pending_to_finish = MakeChannelNodeSet();
  {
    std::lock_guard links_lock(links_mutex_);
    [[maybe_unused]] const bool link_erased =
        logical_links_.erase(connection_handle) > 0;

    std::lock_guard lock(channels_mutex());
    uint32_t key = L2capChannel::MakeKey(connection_handle, 0);
    auto channel_it = channels_by_local_cid_.lower_bound(key);
    while (channel_it != channels_by_local_cid_.end()) {
      L2capChannel& channel = (channel_it++)->second;
      if (channel.connection_handle() == connection_handle) {
        auto node = DeregisterChannelLocked(channel);
        channels_to_close.insert(std::move(node));
      }
    }
    for (auto it = pending_close_channels_.begin();
         it != pending_close_channels_.end();) {
      L2capChannelNode& node = *it++;
      if (node.mapped().connection_handle() == connection_handle) {
        InsertNode(pending_to_finish, TakeNode(pending_close_channels_, node));
      }
    }
#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
    if (link_erased && state_update_callback_) {
      state_update_callback_(
          L2capSignalingStateRemoved{.connection_handle = connection_handle});
    }
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  }
  // Close pending-close channels before active ones so an earlier-disconnected
  // channel closes before a reacquired channel sharing the same CID.
  CloseAndDestroyNodes(pending_to_finish);
  for (auto& [key, channel] : channels_to_close) {
    channel.Close();
  }

  status_tracker_.HandleAclDisconnectionComplete(connection_handle);
}

void L2capChannelManager::HandleDisconnectionComplete(
    const L2capStatusTracker::DisconnectParams& params) {
  // Prevent deletion of fixed or null channels via L2CAP signaling
  // disconnection events.
  if (IsFixedChannel(params.local_cid) || IsFixedChannel(params.remote_cid)) {
    PW_LOG_WARN(
        "btproxy: Ignoring Disconnection Complete with non-dynamic CID "
        "(local_cid=%#x, remote_cid=%#x) on connection %#x",
        params.local_cid,
        params.remote_cid,
        params.connection_handle);
    return;
  }

  {
    std::lock_guard lock(channels_mutex());
    uint32_t key =
        L2capChannel::MakeKey(params.connection_handle, params.local_cid);
    auto it = channels_by_local_cid_.find(key);
    if (it != channels_by_local_cid_.end() &&
        it->second.remote_cid() == params.remote_cid) {
      it->second.PrepareForDeferredClose();
      auto node = DeregisterChannelLocked(it->second);
      InsertNode(pending_close_channels_, std::move(node));
    }
  }
  status_tracker_.HandleDisconnectionComplete(params);
}

void L2capChannelManager::DeliverPendingEvents() {
  for (;;) {
    UniquePtr<L2capChannelNode> node;
    {
      std::lock_guard lock(channels_mutex());
      if (!pending_close_channels_.empty()) {
        node =
            TakeNode(pending_close_channels_, *pending_close_channels_.begin());
      }
    }
    if (node == nullptr) {
      break;
    }
    node->mapped().Close();
  }
  status_tracker_.DeliverPendingEvents();
}

Status L2capChannelManager::AddConnection(uint16_t connection_handle,
                                          AclTransportType transport) {
  std::lock_guard lock(links_mutex_);
  auto result = logical_links_.try_emplace(connection_handle,
                                           connection_handle,
                                           transport,
                                           *this,
                                           acl_data_channel_);
  if (!result.has_value()) {
    return Status::ResourceExhausted();
  }
  if (!result->second) {
    return Status::AlreadyExists();
  }

  Status status = result->first->second.Init();
  if (!status.ok()) {
    logical_links_.erase(result->first);
    return status;
  }

  PW_LOG_INFO("Added L2CAP connection %#x", connection_handle);
  return OkStatus();
}

Status L2capChannelManager::SendFlowControlCreditInd(
    uint16_t connection_handle,
    uint16_t channel_id,
    uint16_t credits,
    multibuf::MultiBufAllocator& multibuf_allocator) {
  std::lock_guard lock(links_mutex_);
  auto iter = logical_links_.find(connection_handle);
  if (iter == logical_links_.end()) {
    return Status::NotFound();
  }
  return iter->second.SendFlowControlCreditInd(
      channel_id, credits, multibuf_allocator);
}

std::optional<uint16_t> L2capChannelManager::MaxDataPacketLengthForTransport(
    AclTransportType transport) const {
  return acl_data_channel_.MaxDataPacketLengthForTransport(transport);
}

Result<uint16_t> L2capChannelManager::MaxL2capPayloadSize(
    AclTransportType transport) const {
  std::optional<uint16_t> max_acl_length =
      MaxDataPacketLengthForTransport(transport);
  if (!max_acl_length.has_value()) {
    return Status::FailedPrecondition();
  }
  if (*max_acl_length <= emboss::BasicL2capHeader::IntrinsicSizeInBytes()) {
    return Status::FailedPrecondition();
  }
  return static_cast<uint16_t>(
      *max_acl_length - emboss::BasicL2capHeader::IntrinsicSizeInBytes());
}

#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
void L2capChannelManager::RegisterStateUpdateCallback(
    L2capStateUpdateCallback&& callback) {
  std::lock_guard link_lock(links_mutex_);
  std::lock_guard channel_lock(channels_mutex());
  state_update_callback_ = std::move(callback);
}

Status L2capChannelManager::RecoverFromSnapshot(const L2capSnapshot* snapshot) {
  if (snapshot == nullptr) {
    PW_LOG_ERROR("Cannot recover from null L2CAP snapshot pointer");
    return Status::InvalidArgument();
  }

  if (snapshot->snapshot_incomplete) {
    PW_LOG_ERROR("Cannot recover from incomplete L2CAP snapshot");
    return Status::DataLoss();
  }

  // Since each logical link has exactly one signaling channel, we only need to
  // loop through the signaling states to restore them.
  for (const L2capSignalingStateSnapshot& signaling_state :
       snapshot->l2cap_signaling_states) {
    uint16_t handle = signaling_state.connection_handle;
    AclTransportType transport = signaling_state.transport;

    if (!acl_data_channel_.HasAclConnection(handle)) {
      PW_LOG_ERROR("ACL connection %#x not restored prior to L2CAP recovery",
                   handle);
      return Status::FailedPrecondition();
    }

    Status l2cap_status = AddConnection(handle, transport);
    if (!l2cap_status.ok() && l2cap_status != Status::AlreadyExists()) {
      PW_LOG_ERROR("Could not add L2CAP connection for %#x: %s",
                   handle,
                   l2cap_status.str());
      return l2cap_status;
    }

    {
      std::lock_guard lock(links_mutex_);
      auto link_iter = logical_links_.find(handle);
      PW_ASSERT(link_iter != logical_links_.end());
      link_iter->second.SetSignalingNextIdentifier(
          signaling_state.next_identifier);
    }
  }

  {
    std::lock_guard lock(channels_mutex());
    restored_snapshot_ = snapshot;
  }
  PW_LOG_INFO("Restored L2CAP state from snapshot");
  return OkStatus();
}

void L2capChannelManager::CompleteRecovery() {
  std::lock_guard link_lock(links_mutex_);
  std::lock_guard channel_lock(channels_mutex());
  if (restored_snapshot_ == nullptr) {
    return;
  }

  for (const L2capChannelSnapshot& channel :
       restored_snapshot_->l2cap_channels) {
    uint32_t key =
        L2capChannel::MakeKey(channel.connection_handle, channel.local_cid);
    if (channels_by_local_cid_.find(key) == channels_by_local_cid_.end() &&
        state_update_callback_) {
      PW_LOG_INFO(
          "Sweeping abandoned L2CAP channel: connection %#x, local CID %#x",
          channel.connection_handle,
          channel.local_cid);
      state_update_callback_(L2capChannelRemoved{
          .connection_handle = channel.connection_handle,
          .local_cid = channel.local_cid,
      });
    }
  }

  restored_snapshot_ = nullptr;
}

void L2capChannelManager::NotifySignalingStateUpdate(
    uint16_t connection_handle,
    AclTransportType transport,
    uint8_t next_identifier) const {
  if (state_update_callback_) {
    state_update_callback_(L2capSignalingStateSnapshot{
        .connection_handle = connection_handle,
        .transport = transport,
        .next_identifier = next_identifier,
    });
  }
}

void L2capChannelManager::NotifyChannelStateUpdate(
    const L2capChannel& channel) const {
  if (channel.IsSignalingChannel()) {
    return;
  }
  if (state_update_callback_) {
    state_update_callback_(channel.CaptureSnapshot());
  }
}

Status L2capChannelManager::RecoverCreditBasedFlowControlChannel(
    ConnectionHandle connection_handle,
    ConnectionOrientedChannelConfig& rx_config,
    ConnectionOrientedChannelConfig& tx_config) {
  std::lock_guard lock(channels_mutex());
  if (restored_snapshot_ == nullptr) {
    return OkStatus();
  }

  for (const L2capChannelSnapshot& channel :
       restored_snapshot_->l2cap_channels) {
    const bool channel_matches =
        channel.connection_handle == cpp23::to_underlying(connection_handle) &&
        channel.local_cid == rx_config.cid &&
        channel.remote_cid == tx_config.cid &&
        channel.mode == L2capChannelMode::kCreditBasedFlowControl;
    if (channel_matches) {
      const bool data_loss_occurred =
          channel.rx_engine.sdu_in_progress ||
          channel.tx_engine.sdu_in_progress ||
          channel.acl_recombination_in_progress ||
          acl_data_channel_.HasDroppedPackets(
              cpp23::to_underlying(connection_handle));
      if (!channel.allow_data_loss && data_loss_occurred) {
        PW_LOG_WARN("L2CAP channel %#x recovery rejected: data loss occurred",
                    rx_config.cid);
        return Status::Cancelled();
      }
#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_CREDIT_SNAPSHOT_UPDATES
      rx_config.credits = channel.rx_engine.remaining_credits;
      tx_config.credits = channel.tx_engine.remaining_credits;
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_CREDIT_SNAPSHOT_UPDATES
      break;
    }
  }

  return OkStatus();
}

Status L2capChannelManager::RecoverBasicModeChannel(
    ConnectionHandle connection_handle,
    uint16_t local_cid,
    uint16_t remote_cid) {
  std::lock_guard lock(channels_mutex());
  if (restored_snapshot_ == nullptr) {
    return OkStatus();
  }

  for (const L2capChannelSnapshot& channel :
       restored_snapshot_->l2cap_channels) {
    const bool channel_matches =
        channel.connection_handle == cpp23::to_underlying(connection_handle) &&
        channel.local_cid == local_cid && channel.remote_cid == remote_cid &&
        channel.mode == L2capChannelMode::kBasic;
    if (channel_matches) {
      const bool data_loss_occurred =
          channel.acl_recombination_in_progress ||
          acl_data_channel_.HasDroppedPackets(
              cpp23::to_underlying(connection_handle));
      if (!channel.allow_data_loss && data_loss_occurred) {
        PW_LOG_WARN("L2CAP channel %#x recovery rejected: data loss occurred",
                    local_cid);
        return Status::Cancelled();
      }
      break;
    }
  }

  return OkStatus();
}

void L2capChannelManager::CreateSilentCreditBasedFlowControlChannel(
    ConnectionHandle connection_handle,
    const ConnectionOrientedChannelConfig& rx_config,
    const ConnectionOrientedChannelConfig& tx_config) {
  uint32_t key = L2capChannel::MakeKey(cpp23::to_underlying(connection_handle),
                                       rx_config.cid);
  MultiBufReceiveFunction no_op_receive_fn = [](multibuf::MultiBuf) {};

  auto silent_node = CreateChannel(key,
                                   &multibuf_allocator_,
                                   cpp23::to_underlying(connection_handle),
                                   AclTransportType::kLe,
                                   rx_config.cid,
                                   tx_config.cid,
                                   /*event_fn=*/nullptr,
                                   rx_config.allow_data_loss);
  if (!silent_node.ok()) {
    PW_LOG_ERROR(
        "Failed to create silent credit-based flow control L2CAP channel %#x: "
        "%s",
        rx_config.cid,
        silent_node.status().str());
    return;
  }
  Status status = silent_node.value()->mapped().InitCreditBasedFlowControl(
      rx_config, tx_config, std::move(no_op_receive_fn));
  if (!status.ok()) {
    PW_LOG_ERROR(
        "Failed to initialize silent credit-based flow control L2CAP channel "
        "%#x: %s",
        rx_config.cid,
        status.str());
    return;
  }
  silent_node.value()->mapped().Start();
  silent_node.value()->mapped().Stop();
  status = RegisterChannel(std::move(silent_node.value()));
  if (!status.ok()) {
    PW_LOG_ERROR(
        "Failed to register silent credit-based flow control L2CAP channel "
        "%#x: %s",
        rx_config.cid,
        status.str());
  }
}

void L2capChannelManager::CreateSilentBasicChannel(
    ConnectionHandle connection_handle,
    uint16_t local_cid,
    uint16_t remote_cid,
    AclTransportType transport) {
  uint32_t key =
      L2capChannel::MakeKey(cpp23::to_underlying(connection_handle), local_cid);
  BufferReceiveFunction no_op_payload_from_controller_fn =
      [](ConstByteSpan, ConnectionHandle, uint16_t, uint16_t) { return true; };
  BufferReceiveFunction no_op_payload_from_host_fn =
      [](ConstByteSpan, ConnectionHandle, uint16_t, uint16_t) { return true; };

  auto silent_node = CreateChannel(key,
                                   &multibuf_allocator_,
                                   cpp23::to_underlying(connection_handle),
                                   transport,
                                   local_cid,
                                   remote_cid,
                                   /*event_fn=*/nullptr);
  if (!silent_node.ok()) {
    PW_LOG_ERROR("Failed to create silent basic mode L2CAP channel %#x: %s",
                 local_cid,
                 silent_node.status().str());
    return;
  }
  Status status = silent_node.value()->mapped().InitBasic(
      variant_cast<L2capChannel::FromControllerFn>(
          std::move(no_op_payload_from_controller_fn)),
      variant_cast<L2capChannel::FromHostFn>(
          std::move(no_op_payload_from_host_fn)));
  if (!status.ok()) {
    PW_LOG_ERROR("Failed to initialize silent basic mode L2CAP channel %#x: %s",
                 local_cid,
                 status.str());
    return;
  }
  silent_node.value()->mapped().Start();
  silent_node.value()->mapped().Stop();
  status = RegisterChannel(std::move(silent_node.value()));
  if (!status.ok()) {
    PW_LOG_ERROR("Failed to register silent basic mode L2CAP channel %#x: %s",
                 local_cid,
                 status.str());
  }
}
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY

void L2capChannelManager::ResetLogicalLinksLocked() {
  logical_links_.clear();
#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  {
    std::lock_guard lock(channels_mutex());
    restored_snapshot_ = nullptr;
  }
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
}

Result<UniquePtr<ChannelProxy>>
L2capChannelManager::DoInterceptBasicModeChannel(
    BasicModeChannelConfig config,
    BufferReceiveFunction&& payload_from_controller_fn,
    BufferReceiveFunction&& payload_from_host_fn,
    ChannelEventCallback&& event_fn) {
  std::lock_guard links_lock(links_mutex_);

#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  Status recovery_status = RecoverBasicModeChannel(config.connection_handle,
                                                   config.local_channel_id,
                                                   config.remote_channel_id);
  if (recovery_status == Status::Cancelled()) {
    CreateSilentBasicChannel(config.connection_handle,
                             config.local_channel_id,
                             config.remote_channel_id,
                             config.transport);
    return recovery_status;
  }
  if (!recovery_status.ok()) {
    return recovery_status;
  }
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY

  auto link_iter =
      logical_links_.find(static_cast<uint16_t>(config.connection_handle));
  if (link_iter == logical_links_.end()) {
    PW_LOG_WARN(
        "Attempt to create BasicL2capChannel for non-existent connection: %#x",
        static_cast<uint16_t>(config.connection_handle));
    return Status::InvalidArgument();
  }
  if (!acl_data_channel_.HasAclConnection(
          static_cast<uint16_t>(config.connection_handle))) {
    return Status::Unavailable();
  }
  if (!L2capChannel::AreValidParameters(
          static_cast<uint16_t>(config.connection_handle),
          config.local_channel_id,
          config.remote_channel_id)) {
    return Status::InvalidArgument();
  }

  uint32_t key = L2capChannel::MakeKey(
      static_cast<uint16_t>(config.connection_handle), config.local_channel_id);

  PW_TRY_ASSIGN(UniquePtr<L2capChannelNode> channel_node,
                CreateChannel(key,
                              &multibuf_allocator_,
                              static_cast<uint16_t>(config.connection_handle),
                              config.transport,
                              config.local_channel_id,
                              config.remote_channel_id,
                              std::move(event_fn),
                              config.allow_data_loss));

  std::optional<uint16_t> max_l2cap_payload_size =
      channel_node->mapped().MaxL2capPayloadSize();
  if (!max_l2cap_payload_size.has_value()) {
    PW_LOG_ERROR("Maximum L2CAP payload size is not set.");
    return Status::FailedPrecondition();
  }

  UniquePtr<internal::ChannelProxyImpl> channel_proxy =
      impl_.allocator().MakeUnique<internal::ChannelProxyImpl>(
          max_l2cap_payload_size.value(), channel_node->mapped());
  if (channel_proxy == nullptr) {
    return Status::ResourceExhausted();
  }

  PW_TRY(channel_node->mapped().InitBasic(
      variant_cast<L2capChannel::FromControllerFn>(
          std::move(payload_from_controller_fn)),
      variant_cast<L2capChannel::FromHostFn>(std::move(payload_from_host_fn))));

  PW_TRY(channel_proxy->Init());

  PW_TRY(RegisterChannel(std::move(channel_node)));

  channel_proxy->Start();

  return channel_proxy;
}

Result<UniquePtr<ChannelProxy>>
L2capChannelManager::DoInterceptCreditBasedFlowControlChannel(
    ConnectionHandle connection_handle,
    ConnectionOrientedChannelConfig rx_config,
    ConnectionOrientedChannelConfig tx_config,
    MultiBufReceiveFunction&& receive_fn,
    ChannelEventCallback&& event_fn) {
  std::lock_guard links_lock(links_mutex_);

#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY
  Status recovery_status = RecoverCreditBasedFlowControlChannel(
      connection_handle, rx_config, tx_config);
  if (recovery_status == Status::Cancelled()) {
    CreateSilentCreditBasedFlowControlChannel(
        connection_handle, rx_config, tx_config);
    return recovery_status;
  }
  if (!recovery_status.ok()) {
    return recovery_status;
  }
#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY

  auto link_iter = logical_links_.find(cpp23::to_underlying(connection_handle));
  if (link_iter == logical_links_.end()) {
    PW_LOG_WARN("Attempt to create L2capCoc for non-existent connection: %#x",
                cpp23::to_underlying(connection_handle));
    return Status::InvalidArgument();
  }
  if (!acl_data_channel_.HasAclConnection(
          cpp23::to_underlying(connection_handle))) {
    return Status::Unavailable();
  }

  if (!L2capChannel::AreValidParameters(cpp23::to_underlying(connection_handle),
                                        /*local_cid=*/rx_config.cid,
                                        /*remote_cid=*/tx_config.cid)) {
    return Status::InvalidArgument();
  }

  uint32_t key = L2capChannel::MakeKey(cpp23::to_underlying(connection_handle),
                                       rx_config.cid);

  PW_TRY_ASSIGN(UniquePtr<L2capChannelNode> channel_node,
                CreateChannel(key,
                              &multibuf_allocator_,
                              cpp23::to_underlying(connection_handle),
                              AclTransportType::kLe,
                              rx_config.cid,
                              tx_config.cid,
                              std::move(event_fn),
                              rx_config.allow_data_loss));

  std::optional<uint16_t> max_l2cap_payload_size =
      channel_node->mapped().MaxL2capPayloadSize();
  if (!max_l2cap_payload_size.has_value()) {
    PW_LOG_ERROR("Maximum L2CAP payload size is not set.");
    return Status::FailedPrecondition();
  }

  UniquePtr<internal::ChannelProxyImpl> channel_proxy =
      impl_.allocator().MakeUnique<internal::ChannelProxyImpl>(
          max_l2cap_payload_size.value(), channel_node->mapped());
  if (channel_proxy == nullptr) {
    return Status::ResourceExhausted();
  }

  PW_TRY(channel_node->mapped().InitCreditBasedFlowControl(
      rx_config, tx_config, std::move(receive_fn)));

  PW_TRY(channel_proxy->Init());

  PW_TRY(RegisterChannel(std::move(channel_node)));

  channel_proxy->Start();

  return channel_proxy;
}

namespace internal {

void L2capChannelManagerImpl::OnDeregister(const L2capChannel& channel) {
  if (lrd_channel_ != manager_.channels_by_local_cid_.end() &&
      &lrd_channel_->second == &channel) {
    manager_.Advance(lrd_channel_);
  }
  if (round_robin_terminus_ != manager_.channels_by_local_cid_.end() &&
      &round_robin_terminus_->second == &channel) {
    manager_.Advance(round_robin_terminus_);
  }
}

void L2capChannelManagerImpl::OnDeletion() {
  if (manager_.channels_by_local_cid_.empty()) {
    lrd_channel_ = manager_.channels_by_local_cid_.end();
    round_robin_terminus_ = manager_.channels_by_local_cid_.end();
  }
}

}  // namespace internal
}  // namespace pw::bluetooth::proxy
