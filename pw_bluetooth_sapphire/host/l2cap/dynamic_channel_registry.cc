// Copyright 2023 The Pigweed Authors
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

#include "pw_bluetooth_sapphire/internal/host/l2cap/dynamic_channel_registry.h"

#include <pw_assert/check.h>

#include <utility>

#include "pw_bluetooth_sapphire/internal/host/common/log.h"
#include "pw_bluetooth_sapphire/internal/host/l2cap/l2cap_defs.h"

namespace bt::l2cap::internal {
void DynamicChannelRegistry::Close() {
  // Destroy all channels first so no signaling callbacks or timers fire back
  // into this registry while pending open callbacks are being notified.
  channels_.clear();

  // Complete any pending outbound channel open callbacks with nullptr so
  // callers are not left waiting indefinitely when the link closes.
  auto pending_opens = std::exchange(pending_opens_, {});
  for (auto& [id, pending] : pending_opens) {
    if (pending.pass_failed && pending.callback) {
      pending.callback(nullptr);
    }
  }
}

// Run return callbacks on the L2CAP thread. LogicalLink takes care of out-of-
// thread dispatch for delivering the pointer to the channel.
void DynamicChannelRegistry::OpenOutbound(Psm psm,
                                          ChannelParameters params,
                                          DynamicChannelCallback open_cb) {
  const ChannelId id = FindAvailableChannelId();
  if (id == kInvalidChannelId) {
    bt_log(ERROR, "l2cap", "No dynamic channel IDs available");
    open_cb(nullptr);
    return;
  }

  auto iter = channels_.emplace(id, MakeOutbound(psm, id, params)).first;
  DynamicChannel* channel = iter->second.get();
  if (auto cb = channel_change_cb_) {
    auto self = GetWeakPtr();
    (*cb)(psm, /*added=*/true);
    if (!self.is_alive() || FindChannelByLocalId(id) != channel) {
      if (open_cb) {
        open_cb(nullptr);
      }
      return;
    }
  }
  ActivateChannel(channel, std::move(open_cb), /*pass_failed=*/true);
}

void DynamicChannelRegistry::CloseChannel(ChannelId local_cid,
                                          fit::closure close_callback) {
  DynamicChannel* channel = FindChannelByLocalId(local_cid);
  if (!channel) {
    close_callback();
    return;
  }

  PW_DCHECK(channel->IsConnected());
  auto disconn_done_cb =
      [self = GetWeakPtr(), close_cb = std::move(close_callback), channel] {
        if (!self.is_alive()) {
          close_cb();
          return;
        }
        self->RemoveChannel(channel);
        close_cb();
      };
  channel->Disconnect(std::move(disconn_done_cb));
}

DynamicChannelRegistry::DynamicChannelRegistry(
    uint16_t max_num_channels,
    DynamicChannelCallback close_cb,
    ServiceRequestCallback service_request_cb,
    bool random_channel_ids)
    : WeakSelf(this),
      max_num_channels_(max_num_channels),
      close_cb_(std::move(close_cb)),
      service_request_cb_(std::move(service_request_cb)),
      random_channel_ids_(random_channel_ids) {
  PW_DCHECK(max_num_channels > 0);
  PW_DCHECK(max_num_channels < 65473);
  PW_DCHECK(close_cb_);
  PW_DCHECK(service_request_cb_);
}

std::optional<DynamicChannelRegistry::ServiceInfo>
DynamicChannelRegistry::FindService(Psm psm) {
  return service_request_cb_(psm);
}

DynamicChannel* DynamicChannelRegistry::OpenInbound(ServiceInfo&& service_info,
                                                    Psm psm,
                                                    ChannelId local_cid,
                                                    ChannelId remote_cid) {
  PW_DCHECK(local_cid != kInvalidChannelId);

  auto iter =
      channels_
          .emplace(local_cid,
                   MakeInbound(
                       psm, local_cid, remote_cid, service_info.channel_params))
          .first;
  DynamicChannel* channel = iter->second.get();
  if (auto cb = channel_change_cb_) {
    auto self = GetWeakPtr();
    (*cb)(psm, /*added=*/true);
    if (!self.is_alive() || FindChannelByLocalId(local_cid) != channel) {
      return nullptr;
    }
  }
  ActivateChannel(channel,
                  std::move(service_info.channel_cb),
                  /*pass_failed=*/false);
  return channel;
}

ChannelId DynamicChannelRegistry::FindAvailableChannelId() {
  uint16_t offset = 0;
  if (random_channel_ids_) {
    random_generator()->GetInt(offset, max_num_channels_);
  }
  for (uint16_t i = 0; i < max_num_channels_; i++) {
    ChannelId id = static_cast<ChannelId>(kFirstDynamicChannelId +
                                          ((offset + i) % max_num_channels_));
    if (channels_.count(id) == 0) {
      return id;
    }
  }

  return kInvalidChannelId;
}

size_t DynamicChannelRegistry::AliveChannelCount() const {
  return channels_.size();
}

DynamicChannel* DynamicChannelRegistry::FindChannelByLocalId(
    ChannelId local_cid) const {
  auto iter = channels_.find(local_cid);
  if (iter == channels_.end()) {
    return nullptr;
  }
  return iter->second.get();
}

DynamicChannel* DynamicChannelRegistry::FindChannelByRemoteId(
    ChannelId remote_cid) const {
  for (auto& [id, channel_ptr] : channels_) {
    if (channel_ptr->remote_cid() == remote_cid) {
      return channel_ptr.get();
    }
  }
  return nullptr;
}

void DynamicChannelRegistry::ForEach(
    fit::function<void(DynamicChannel*)> f) const {
  for (auto iter = channels_.begin(); iter != channels_.end();) {
    // f() may remove the channel from the registry, so get next iterator to
    // avoid invalidation. Only the erased iterator is invalidated.
    auto next = std::next(iter);
    f(iter->second.get());
    iter = next;
  }
}

void DynamicChannelRegistry::ActivateChannel(
    DynamicChannel* channel,
    DynamicChannelCallback open_callback,
    bool pass_failed) {
  const ChannelId local_cid = channel->local_cid();
  auto [iter, inserted] = pending_opens_.emplace(
      local_cid, PendingOpen{std::move(open_callback), pass_failed});
  PW_DCHECK(inserted);

  // It's safe to capture |this| here because the callback will be owned by the
  // DynamicChannel, which this registry owns.
  auto return_chan = [this, channel, local_cid]() {
    auto node = pending_opens_.extract(local_cid);
    if (node.empty()) {
      return;
    }
    PendingOpen pending = std::move(node.mapped());

    if (channel->IsOpen()) {
      channel->set_opened();
      if (pending.callback) {
        pending.callback(channel);
      }
      return;
    }

    bt_log(DEBUG,
           "l2cap",
           "Failed to open dynamic channel %#.4x (remote %#.4x) for PSM %#.4x",
           channel->local_cid(),
           channel->remote_cid(),
           channel->psm());

    // TODO(fxbug.dev/42057179): Maybe negotiate channel parameters here?
    // For now, just disconnect the channel. |pending| is already on the stack
    // so it remains valid even if Disconnect synchronously destroys |channel|.
    auto disconn_done_cb = [self = GetWeakPtr(), channel] {
      if (!self.is_alive()) {
        return;
      }
      self->RemoveChannel(channel);
    };
    channel->Disconnect(std::move(disconn_done_cb));

    if (pending.pass_failed && pending.callback) {
      pending.callback(nullptr);
    }
  };

  channel->Open(std::move(return_chan));
}

void DynamicChannelRegistry::OnChannelDisconnected(DynamicChannel* channel) {
  if (channel->opened()) {
    auto self = GetWeakPtr();
    close_cb_(channel);
    if (!self.is_alive()) {
      return;
    }
  }
  RemoveChannel(channel);
}

void DynamicChannelRegistry::RemoveChannel(DynamicChannel* channel) {
  PW_DCHECK(channel);
  PW_DCHECK(!channel->IsConnected());

  auto iter = channels_.find(channel->local_cid());
  if (iter == channels_.end()) {
    return;
  }

  if (channel != iter->second.get()) {
    return;
  }

  pending_opens_.erase(channel->local_cid());
  const Psm psm = iter->second->psm();
  channels_.erase(iter);
  if (auto cb = channel_change_cb_) {
    (*cb)(psm, /*added=*/false);
  }
}

}  // namespace bt::l2cap::internal
