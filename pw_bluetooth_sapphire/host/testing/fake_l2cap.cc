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

#include "pw_bluetooth_sapphire/internal/host/testing/fake_l2cap.h"

#include <pw_assert/check.h>
#include <pw_bytes/endian.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

#include "pw_bluetooth_sapphire/internal/host/common/log.h"
#include "pw_bluetooth_sapphire/internal/host/testing/fake_dynamic_channel.h"

namespace bt::testing {

FakeL2cap::FakeL2cap(SendFrameCallback send_frame_callback,
                     UnexpectedPduCallback unexpected_pdu_callback,
                     l2cap::ChannelId largest_channel_id)
    : send_frame_callback_(std::move(send_frame_callback)),
      unexpected_pdu_callback_(std::move(unexpected_pdu_callback)),
      largest_channel_id_(largest_channel_id) {
  PW_CHECK(send_frame_callback_);
  PW_CHECK(unexpected_pdu_callback_);
  PW_CHECK(largest_channel_id_ >= l2cap::kFirstDynamicChannelId);
}

FakeL2cap::~FakeL2cap() {
  // Detach and close all dynamic channels before destroying them so any
  // ChannelDeletedCallback sees closed channels and an empty map.
  auto channels = std::move(dynamic_channels_);
  dynamic_channels_.clear();
  for (auto& [conn, conn_channels] : channels) {
    for (auto& [local_cid, channel] : conn_channels) {
      channel->set_closed();
    }
  }
}

void FakeL2cap::RegisterHandler(l2cap::ChannelId cid,
                                ChannelReceiveCallback callback) {
  PW_CHECK(cid != l2cap::kInvalidChannelId);
  PW_CHECK(cid < l2cap::kFirstDynamicChannelId);
  PW_CHECK(callback);
  if (callbacks_.find(cid) != callbacks_.end()) {
    bt_log(WARN,
           "fake-hci",
           "Overwriting previous handler for Channel ID %hu",
           cid);
  }
  callbacks_.insert_or_assign(cid, std::move(callback));
}

void FakeL2cap::RegisterService(l2cap::Psm psm,
                                FakeDynamicChannelCallback callback) {
  PW_CHECK(callback);
  if (registered_services_.find(psm) != registered_services_.end()) {
    bt_log(WARN, "fake-hci", "Overwriting previous handler for PSM %.4hu", psm);
  }
  registered_services_.insert_or_assign(psm, std::move(callback));
}

bool FakeL2cap::RegisterDynamicChannel(hci_spec::ConnectionHandle conn,
                                       l2cap::Psm psm,
                                       l2cap::ChannelId local_cid,
                                       l2cap::ChannelId remote_cid) {
  PW_CHECK(local_cid >= l2cap::kFirstDynamicChannelId);
  if (local_cid > largest_channel_id_) {
    bt_log(
        ERROR,
        "fake-hci",
        "Channel ID %hu on handle %hu exceeds largest dynamic Channel ID %hu",
        local_cid,
        conn,
        largest_channel_id_);
    return false;
  }
  auto channel_map = dynamic_channels_.find(conn);
  if (channel_map != dynamic_channels_.end() &&
      channel_map->second.find(local_cid) != channel_map->second.end()) {
    bt_log(ERROR,
           "fake-hci",
           "Dynamic channel already exists at handle %hu and Channel ID %hu",
           conn,
           local_cid);
    return false;
  }
  if (!ServiceRegisteredForPsm(psm)) {
    bt_log(ERROR,
           "fake-hci",
           "No service registered for PSM %hu on handle %hu",
           psm,
           conn);
    return false;
  }
  dynamic_channels_[conn].emplace(
      local_cid,
      std::make_unique<FakeDynamicChannel>(conn, psm, local_cid, remote_cid));
  return true;
}

bool FakeL2cap::RegisterDynamicChannelWithPsm(hci_spec::ConnectionHandle conn,
                                              l2cap::ChannelId local_cid) {
  auto channel = FindDynamicChannelByLocalId(conn, local_cid);
  if (!channel.is_alive()) {
    return false;
  }
  PW_CHECK(channel->opened());
  auto psm_iter = registered_services_.find(channel->psm());
  if (psm_iter == registered_services_.end()) {
    bt_log(ERROR,
           "fake-hci",
           "No service registered for PSM %hu on handle %hu channel %hu",
           channel->psm(),
           conn,
           local_cid);
    return false;
  }
  psm_iter->second(channel);
  if (!channel.is_alive()) {
    return false;
  }
  // If the callback does not assign a send_packet_callback, default to
  // FakeL2cap's version. Outgoing B-frames carry the peer's destination CID
  // (remote_cid) in the L2CAP header.
  if (!channel->send_packet_callback()) {
    auto send_cb = [this, channel](const ByteBuffer& packet) {
      if (channel.is_alive() && channel->opened()) {
        send_frame_callback_(channel->handle(), channel->remote_cid(), packet);
      }
    };
    channel->set_send_packet_callback(std::move(send_cb));
  }
  return true;
}

bool FakeL2cap::ServiceRegisteredForPsm(l2cap::Psm psm) {
  return registered_services_.find(psm) != registered_services_.end();
}

l2cap::ChannelId FakeL2cap::FindAvailableDynamicChannelId(
    hci_spec::ConnectionHandle conn) {
  auto channel_map = dynamic_channels_.find(conn);
  // If there are no dynamic channel connections on the ConnectHandle, assign
  // it the first ID
  if (channel_map == dynamic_channels_.end()) {
    return l2cap::kFirstDynamicChannelId;
  }
  // Iterate in uint32_t so incrementing past 0xFFFF (kLastACLDynamicChannelId)
  // terminates instead of wrapping uint16_t.
  for (uint32_t id = l2cap::kFirstDynamicChannelId; id <= largest_channel_id_;
       ++id) {
    auto cid = static_cast<l2cap::ChannelId>(id);
    if (channel_map->second.count(cid) == 0) {
      return cid;
    }
  }
  return l2cap::kInvalidChannelId;
}

FakeDynamicChannel::WeakPtr FakeL2cap::FindDynamicChannelByLocalId(
    hci_spec::ConnectionHandle conn, l2cap::ChannelId local_cid) {
  auto channel_map = dynamic_channels_.find(conn);
  if (channel_map == dynamic_channels_.end()) {
    return FakeDynamicChannel::WeakPtr();
  }
  auto channel = channel_map->second.find(local_cid);
  if (channel == channel_map->second.end()) {
    return FakeDynamicChannel::WeakPtr();
  }
  return channel->second->GetWeakPtr();
}

FakeDynamicChannel::WeakPtr FakeL2cap::FindDynamicChannelByRemoteId(
    hci_spec::ConnectionHandle conn, l2cap::ChannelId remote_cid) {
  auto channel_map = dynamic_channels_.find(conn);
  if (channel_map == dynamic_channels_.end()) {
    return FakeDynamicChannel::WeakPtr();
  }
  for (auto& [id, channel_ptr] : channel_map->second) {
    if (channel_ptr->remote_cid() == remote_cid) {
      return channel_ptr->GetWeakPtr();
    }
  }
  return FakeDynamicChannel::WeakPtr();
}

void FakeL2cap::DeleteDynamicChannelByLocalId(hci_spec::ConnectionHandle conn,
                                              l2cap::ChannelId local_cid) {
  auto channel_map = dynamic_channels_.find(conn);
  if (channel_map == dynamic_channels_.end()) {
    bt_log(ERROR, "hci-fake", "Attempt to delete unregistered channel.");
    return;
  }
  auto channel = channel_map->second.find(local_cid);
  if (channel == channel_map->second.end()) {
    bt_log(ERROR, "hci-fake", "Attempt to delete unregistered channel.");
    return;
  }
  // Erase from the map and mark closed before destroying the channel so
  // ChannelDeletedCallback sees the updated state and freed local_cid.
  std::unique_ptr<FakeDynamicChannel> removed = std::move(channel->second);
  channel_map->second.erase(channel);
  removed->set_closed();
}

void FakeL2cap::DeleteDynamicChannelsForConnection(
    hci_spec::ConnectionHandle conn) {
  auto channel_map = dynamic_channels_.find(conn);
  if (channel_map == dynamic_channels_.end()) {
    return;
  }
  auto conn_channels = std::move(channel_map->second);
  dynamic_channels_.erase(channel_map);
  for (auto& [local_cid, channel] : conn_channels) {
    channel->set_closed();
  }
}

void FakeL2cap::HandlePdu(hci_spec::ConnectionHandle conn,
                          const ByteBuffer& pdu) {
  if (pdu.size() < sizeof(l2cap::BasicHeader)) {
    bt_log(WARN, "fake-hci", "malformed L2CAP packet!");
    return;
  }

  // Extract channel ID and strip the L2CAP header from the pdu.
  const auto& header = pdu.To<l2cap::BasicHeader>();
  l2cap::ChannelId cid =
      pw::bytes::ConvertOrderFrom(cpp20::endian::little, header.channel_id);
  constexpr size_t kHeaderLen = sizeof(l2cap::BasicHeader);
  uint16_t payload_len =
      pw::bytes::ConvertOrderFrom(cpp20::endian::little, header.length);
  if (payload_len != pdu.size() - kHeaderLen) {
    bt_log(WARN,
           "fake-hci",
           "Malformed L2CAP packet on handle %hu: header length %hu does not "
           "match remaining %zu bytes",
           conn,
           payload_len,
           pdu.size() - kHeaderLen);
    return;
  }
  auto sdu = DynamicByteBuffer(payload_len);
  pdu.Copy(&sdu, kHeaderLen, payload_len);

  // Execute corresponding handler function based on the channel type.
  if (cid < l2cap::kFirstDynamicChannelId) {
    auto handler = callbacks_.find(cid);
    if (handler == callbacks_.end()) {
      unexpected_pdu_callback_(conn, pdu);
      return;
    }
    handler->second(conn, sdu);
    return;
  }

  auto channel = FindDynamicChannelByLocalId(conn, cid);
  if (channel.is_alive() && channel->opened()) {
    auto& callback = channel->packet_handler_callback();
    if (callback) {
      callback(sdu);
      return;
    }
  }
  unexpected_pdu_callback_(conn, pdu);
}

}  // namespace bt::testing
