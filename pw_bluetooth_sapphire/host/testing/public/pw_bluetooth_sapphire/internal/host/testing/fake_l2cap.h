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

#pragma once
#include <lib/fit/function.h>

#include <memory>
#include <unordered_map>

#include "pw_bluetooth_sapphire/internal/host/common/byte_buffer.h"
#include "pw_bluetooth_sapphire/internal/host/hci-spec/protocol.h"
#include "pw_bluetooth_sapphire/internal/host/l2cap/l2cap_defs.h"
#include "pw_bluetooth_sapphire/internal/host/testing/fake_dynamic_channel.h"

namespace bt::testing {

// This class unpacks data units received from ACL-U and LE-U logical links
// into L2CAP SDUs and then routes them to indvidually-registered handler
// functions. Each FakePeer should have its own FakeL2cap instance and its
// own set of ACL-U and LE-U logical links.
// This class also manages the dynamic L2CAP channels, stored in
// FakeDynamicChannel objects.
// Generally, dynamic channels are created by means of ConnectionRequest packets
// sent over the fixed signaling channel, but FakeL2cap actually holds the
// channels created and modified by those requests.
// Services can register with FakeL2cap and then assign callbacks to individual
// FakeDynamicChannels (based on their PSMs), but those services do not own and
// cannot directly delete or create new channels without using the FakeL2cap
// instance managing those dynamic channels.
class FakeL2cap final {
 public:
  // Entities that instantiate FakeL2cap must provide a
  // SendFrameCallback function to handle adding necessary protocol data unit
  // header information to the packet and actually sending the packet using
  // the associated device.
  using SendFrameCallback = fit::function<void(hci_spec::ConnectionHandle conn,
                                               l2cap::ChannelId cid,
                                               const ByteBuffer& pdu)>;

  // After registering a channel with RegisterHandler, ChannelReceiveCallback
  // is called with a received L2CAP Service Data Unit |sdu| when FakeL2cap
  // handles a packet for the registered channel. Includes the |handle| that
  // the L2CAP packet was received on.
  using ChannelReceiveCallback = fit::function<void(
      hci_spec::ConnectionHandle handle, const ByteBuffer& sdu)>;

  // When FakeL2cap receives a packet with a ChannelID that does not have a
  // registered handler, it calls UnexpectedPduCallback (set via the
  // constructor or defaulted to a no-op). To aid with debugging, this callback
  // takes the entire Protocol Data Unit |pdu| (including the intact L2CAP
  // header). Also includes the |handle| that the L2CAP packet was received on.
  using UnexpectedPduCallback = fit::function<void(
      hci_spec::ConnectionHandle handle, const ByteBuffer& pdu)>;

  // Each service that registers itself on a particular PSM provides a callback
  // that takes a pointer to the FakeDynamicChannel with its
  using FakeDynamicChannelCallback =
      fit::function<void(FakeDynamicChannel::WeakPtr)>;

  // Calls |send_frame_callback| to send packets through the device
  // instantiating the FakeL2cap instance.
  // Calls |unexpected_pdu_callback| for packets received that don't have a
  // handler registered. Omitting |unexpected_pdu_callback| uses a default
  // no-op handler.
  // Assumes the largest possible dynamic channel ID is
  // l2cap::kLastACLDynamicChannelId.
  // Preconditions: |send_frame_callback| and |unexpected_pdu_callback| must be
  // non-empty, and |largest_channel_id| must be >=
  // l2cap::kFirstDynamicChannelId.
  explicit FakeL2cap(
      SendFrameCallback send_frame_callback,
      UnexpectedPduCallback unexpected_pdu_callback = [](auto, auto&) {},
      l2cap::ChannelId largest_channel_id = l2cap::kLastACLDynamicChannelId);
  ~FakeL2cap();

  // Public methods for services/clients that operate over L2CAP channels:

  // Register |callback| to be called when a Service Data Unit (SDU) is
  // received on an L2CAP fixed channel identified by |cid|. |callback| will be
  // retained until overwritten by another RegisterHandler call or this
  // class is destroyed. To remove a specific |callback|, overwrite it by
  // registering a no-op (or other handler) on the corresponding |cid|.
  // Preconditions: |cid| must be a valid fixed channel ID (not
  // l2cap::kInvalidChannelId and < l2cap::kFirstDynamicChannelId) and
  // |callback| must be non-empty. Use RegisterDynamicChannel for dynamic
  // channel management.
  void RegisterHandler(l2cap::ChannelId cid, ChannelReceiveCallback callback);

  // Register a |callback| function that configures a FakeDynamicChannel which
  // operates over a Protocol Service Multiplexer |psm|.
  // RegisterDynamicChannelWithPsm() calls this FakeDynamicChannelCallback once
  // the channel is open.
  // Precondition: |callback| must be non-empty.
  void RegisterService(l2cap::Psm psm, FakeDynamicChannelCallback callback);

  // The following methods are generally for use by the FakeSignalingServer when
  // creating and managing individual FakeDynamicChannel instances.

  // Register a new FakeDynamicChannel with an associated connection handle
  // |conn|, Protocol Service Multiplexer |psm|, remote Channel ID
  // |remote_cid|, and local Channel ID |local_cid|.
  // This channel starts closed, as this function only allocates |local_cid|
  // for the channel without invoking the service callback registered for |psm|.
  // Returns false if |local_cid| exceeds the |largest_channel_id| configured on
  // construction, |local_cid| is already registered on |conn|, or no service is
  // registered for |psm|.
  // Precondition: |local_cid| must be >= l2cap::kFirstDynamicChannelId. Use
  // RegisterHandler for fixed channel management.
  bool RegisterDynamicChannel(hci_spec::ConnectionHandle conn,
                              l2cap::Psm psm,
                              l2cap::ChannelId local_cid,
                              l2cap::ChannelId remote_cid);

  // Call the DynamicChannelCallback associated with the service operating
  // on the channel's PSM once this channel has been opened.
  // Applications should only call this function after confirming that the
  // channel associated with the connection handle |conn| and local channel ID
  // |local_cid| is already open, as the DynamicChannelCallback associated with
  // the PSM will assume that it can operate over the channel.
  // Return status of if the registration was successful.
  bool RegisterDynamicChannelWithPsm(hci_spec::ConnectionHandle conn,
                                     l2cap::ChannelId local_cid);

  // Return true if there is a FakeDynamicChannelCallback registered for
  // Protocol Service Multiplexer |psm|, return false otherwise.
  bool ServiceRegisteredForPsm(l2cap::Psm psm);

  // Methods to observe and manipulate L2CAP channel states:

  // Return the first local dynamic Channel Id that does not already have a
  // FakeDynamicChannel object associated with it. This incrementally checks
  // each individual ID starting from l2cap::kFirstDynamicChannelId up to this
  // FakeL2cap instance's largest_channel_id_, so runtime increases linearly
  // with the number of consecutive registered channels but can be limited by
  // limiting the value of largest_channel_id_ when initializing FakeL2cap. If
  // there are no available Channel IDs, returns l2cap::kInvalidChannelId.
  // Requires identification of the specific ConnectionHandle |conn| associated
  // with this connection.
  l2cap::ChannelId FindAvailableDynamicChannelId(
      hci_spec::ConnectionHandle conn);

  // Find the FakeDynamicChannel object with the local channel ID |local_cid|
  // and connection handle |conn| in the dynamic_channels_ map. If there is no
  // channel registered with the |local_cid|, return a nullptr.
  FakeDynamicChannel::WeakPtr FindDynamicChannelByLocalId(
      hci_spec::ConnectionHandle conn, l2cap::ChannelId local_cid);

  // Find the FakeDynamicChannel object with the connection handle |conn| and
  // local channel ID |remote_cid| in the dynamic_channels_ map. If there is
  // no channel registered with the |remote_cid|, return a nullptr.
  FakeDynamicChannel::WeakPtr FindDynamicChannelByRemoteId(
      hci_spec::ConnectionHandle conn, l2cap::ChannelId remote_cid);

  // Remove the dynamic channel for |conn| and |local_cid| from the map, mark
  // it closed, and destroy it (invoking its ChannelDeletedCallback if set).
  // Dynamic channels must be deleted through this method so FakeL2cap releases
  // |local_cid|.
  void DeleteDynamicChannelByLocalId(hci_spec::ConnectionHandle conn,
                                     l2cap::ChannelId local_cid);

  // Close, detach, and destroy all dynamic channels associated with |conn|.
  void DeleteDynamicChannelsForConnection(hci_spec::ConnectionHandle conn);

  // Validates |pdu|'s BasicHeader and routes its Service Data Unit payload to
  // the handler registered for |conn| and the header's ChannelId. Drops
  // malformed packets whose size or BasicHeader::length is invalid, and
  // forwards intact PDUs for unregistered, closed, or handlerless channels to
  // |unexpected_pdu_callback|.
  void HandlePdu(hci_spec::ConnectionHandle conn, const ByteBuffer& pdu);

  // Return the SendFrameCallback associated with this FakeL2cap instance.
  SendFrameCallback& send_frame_callback() { return send_frame_callback_; }

 private:
  // Function provided by the device that instantiates the FakeL2cap instance
  // that adds PDU header information and actually sends the packet.
  // Declared before dynamic_channels_ so callbacks outlive channel teardown.
  SendFrameCallback send_frame_callback_;

  // Handler function associated with unexpected PDUs. Defaults to a no-op.
  UnexpectedPduCallback unexpected_pdu_callback_;

  // Largest dynamic channel ID this FakeL2cap instance can allocate IDs for.
  // Defaults to l2cap::kLastACLDynamicChannelId.
  l2cap::ChannelId largest_channel_id_;

  // Map of channel IDs and corresponding functions. Use an unordered map for
  // constant-time (in the best case) for search/insertion/deletion when
  // accessing callbacks associated with specific channel IDs.
  std::unordered_map<l2cap::ChannelId, ChannelReceiveCallback> callbacks_;

  // Map of individual channel configuration callbacks associated with
  // individual services.
  std::unordered_map<l2cap::Psm, FakeDynamicChannelCallback>
      registered_services_;

  // Map of dynamically allocated Channel IDs and corresponding channels.
  // Declared last so ~FakeDynamicChannel() runs while callbacks above are still
  // valid.
  std::unordered_map<
      hci_spec::ConnectionHandle,
      std::unordered_map<l2cap::ChannelId, std::unique_ptr<FakeDynamicChannel>>>
      dynamic_channels_;

  BT_DISALLOW_COPY_AND_ASSIGN_ALLOW_MOVE(FakeL2cap);
};

}  // namespace bt::testing
