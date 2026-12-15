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

#include "pw_chre/device_link.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "chre/core/static_nanoapps.h"
#include "chre/util/message_proxy.h"
#include "chre/util/message_proxy_transport.h"
#include "chre/util/system/message_common.h"
#include "chre/util/system/message_hub.h"
#include "chre/util/system/message_hub_callback.h"
#include "chre/util/system/message_router.h"
#include "pw_allocator/testing.h"
#include "pw_allocator/unique_ptr.h"
#include "pw_bytes/span.h"
#include "pw_containers/vector.h"
#include "pw_function/function.h"
#include "pw_intrusive_ptr/intrusive_ptr.h"
#include "pw_unit_test/framework.h"

namespace chre {

// Empty static nanoapp list required by core/static_nanoapps.cc when
// CHRE_VARIANT_SUPPLIES_STATIC_NANOAPP_LIST is enabled.
const StaticNanoappInitFunction kStaticNanoappList[] = {nullptr};
const size_t kStaticNanoappCount = 0;

}  // namespace chre

namespace pw::chre {
namespace {

using ::chre::DeviceMessageDataHeader;
using ::chre::DeviceMessageEndpointServicePayload;
using ::chre::DeviceMessageHeader;
using ::chre::DeviceMessageSessionClosedPayload;
using ::chre::MessageProxy;
using ::chre::MessageProxyTransport;
using ::chre::message::Endpoint;
using ::chre::message::EndpointId;
using ::chre::message::EndpointInfo;
using ::chre::message::EndpointType;
using ::chre::message::MessageHub;
using ::chre::message::MessageHubCallback;
using ::chre::message::MessageHubId;
using ::chre::message::MessageHubInfo;
using ::chre::message::MessageRouterWithStorage;
using ::chre::message::Reason;
using ::chre::message::RpcFormat;
using ::chre::message::ServiceInfo;
using ::chre::message::Session;
using ::chre::message::SESSION_ID_INVALID;
using ::chre::message::SessionId;

constexpr MessageHubId kLocalHub = 0x476f6f6700000002;
constexpr MessageHubId kRemoteHub = 0x476f6f6700000001;
constexpr MessageHubId kBridgedHub = 0x476f6f6700000003;

constexpr size_t kAllocatorBufferSize = 1024;
constexpr size_t kMaxPackets = 8;
constexpr size_t kMaxPacketSize = 192;
static_assert(kMaxPacketSize >= sizeof(DeviceMessageHeader) +
                                    sizeof(DeviceMessageEndpointServicePayload),
              "kMaxPacketSize must hold the largest serialized control packet");

using PacketBuffer = pw::Vector<uint8_t, kMaxPacketSize>;

// Unpacked copies of wire structs so assertions never bind references to
// misaligned members of __attribute__((packed)) headers.
struct DecodedHeader {
  uint8_t opcode;
  uint8_t reserved;
  uint16_t session_id;
  uint32_t payload_len;
  uint64_t src_hub;
  uint64_t dst_hub;
};

struct DecodedDataHeader {
  uint32_t message_type;
  uint32_t permissions;
};

EndpointInfo MakeEndpoint(EndpointId id, const char* name) {
  return EndpointInfo(id,
                      name,
                      /*initVersion=*/1,
                      EndpointType::NANOAPP,
                      /*initRequiredPermissions=*/0);
}

// Stub transport backing the receiver-side MessageProxy in round-trip tests.
class NullTransport : public MessageProxyTransport {
 public:
  PeerRole getPeerRole() const override { return PeerRole::Secondary; }
  bool sendMessage(MessageHubId,
                   uint16_t,
                   const void*,
                   size_t,
                   uint32_t,
                   uint32_t) override {
    return true;
  }
  void onHubRegistered(const MessageHubInfo&) override {}
  void onHubUnregistered(MessageHubId) override {}
  void onEndpointRegistered(MessageHubId, const EndpointInfo&) override {}
  void onEndpointUnregistered(MessageHubId, EndpointId) override {}
  void onEndpointService(MessageHubId,
                         EndpointId,
                         const ServiceInfo&) override {}
  void onEndpointReady(MessageHubId, EndpointId) override {}
  void onSessionOpenRequest(MessageHubId, const Session&) override {}
  void onSessionOpened(MessageHubId, SessionId) override {}
  void onSessionClosed(MessageHubId, SessionId, Reason) override {}
#ifdef CHRE_DATA_FLOW_SUPPORT_ENABLED
  void onRegisterDataFlowSink(
      MessageHubId, ::chre::message::DataFlowSinkRegistration&&) override {}
  void onDataFlowSinkUnregistered(
      MessageHubId,
      const ::chre::message::DataFlowSinkUnregistration&) override {}
  void onDataFlowStopped(MessageHubId,
                         const ::chre::message::DataFlowStopped&) override {}
  void onDataFlowAlert(MessageHubId,
                       const ::chre::message::DataFlowAlert&) override {}
#endif  // CHRE_DATA_FLOW_SUPPORT_ENABLED
};

// Local hub callback registered on the receiver router in session/data tests.
class RecordingHubCallback : public MessageHubCallback {
 public:
  explicit RecordingHubCallback(const EndpointInfo& endpoint)
      : endpoint_(endpoint) {}

  bool onMessageReceived(pw::UniquePtr<std::byte[]>&& data,
                         uint32_t message_type,
                         uint32_t message_permissions,
                         const Session& session,
                         bool /* sent_by_initiator */) override {
    ++received_messages;
    last_message_type = message_type;
    last_message_permissions = message_permissions;
    last_message_session_id = session.sessionId;
    last_payload.clear();
    if (data != nullptr) {
      const auto* bytes = reinterpret_cast<const uint8_t*>(data.get());
      const size_t copy_len = std::min(data.size(), last_payload.max_size());
      last_payload.assign(bytes, bytes + copy_len);
    }
    return true;
  }

  void onSessionOpenRequest(const Session& session) override {
    ++open_request_count;
    last_open_request = session;
  }

  void onSessionOpened(const Session& session) override {
    ++opened_count;
    last_opened_session_id = session.sessionId;
  }

  void onSessionClosed(const Session& session, Reason reason) override {
    ++closed_count;
    last_closed_session_id = session.sessionId;
    last_close_reason = reason;
  }

  void forEachEndpoint(
      const pw::Function<bool(const EndpointInfo&)>& function) override {
    function(endpoint_);
  }

  std::optional<EndpointInfo> getEndpointInfo(EndpointId endpoint_id) override {
    if (endpoint_id == endpoint_.id) {
      return endpoint_;
    }
    return std::nullopt;
  }

  std::optional<EndpointId> getEndpointForService(
      const char* /* service_descriptor */) override {
    return std::nullopt;
  }

  bool doesEndpointHaveService(EndpointId /* endpoint_id */,
                               const char* /* service_descriptor */) override {
    return false;
  }

  void forEachService(
      const pw::Function<bool(const EndpointInfo&, const ServiceInfo&)>&
      /* function */) override {}

  void onHubRegistered(const MessageHubInfo& /* info */) override {}
  void onHubUnregistered(MessageHubId /* id */) override {}
  void onEndpointRegistered(MessageHubId /* hub_id */,
                            EndpointId /* endpoint_id */) override {}
  void onEndpointUnregistered(MessageHubId /* hub_id */,
                              EndpointId /* endpoint_id */) override {}

  // Stack-allocated in tests; lifetime is managed by the test scope.
  void pw_recycle() override {}

  size_t open_request_count = 0;
  Session last_open_request{};
  size_t opened_count = 0;
  SessionId last_opened_session_id = SESSION_ID_INVALID;
  size_t closed_count = 0;
  SessionId last_closed_session_id = SESSION_ID_INVALID;
  Reason last_close_reason = Reason::UNSPECIFIED;
  size_t received_messages = 0;
  uint32_t last_message_type = 0;
  uint32_t last_message_permissions = 0;
  SessionId last_message_session_id = SESSION_ID_INVALID;
  pw::Vector<uint8_t, 32> last_payload;

 private:
  EndpointInfo endpoint_;
};

class DeviceLinkTest : public ::testing::Test {
 protected:
  void TearDown() override {
    EXPECT_EQ(allocator_.metrics().allocated_bytes.value(), 0u);
  }

  bool RecordPacket(pw::ConstByteSpan packet) {
    EXPECT_FALSE(sent_packets_.full());
    EXPECT_LE(packet.size(), kMaxPacketSize);
    if (sent_packets_.full() || packet.size() > kMaxPacketSize) {
      return false;
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(packet.data());
    sent_packets_.emplace_back(bytes, bytes + packet.size());
    return true;
  }

  bool RecordAndForward(pw::ConstByteSpan packet) {
    if (!RecordPacket(packet)) {
      return false;
    }
    receiver_transport_.deserializeAndInject(
        &receiver_proxy_, packet.data(), packet.size());
    return true;
  }

  size_t packet_count() const { return sent_packets_.size(); }

  const PacketBuffer& packet(size_t index) const {
    return sent_packets_[index];
  }

  DecodedHeader packet_header(size_t index) const {
    DeviceMessageHeader wire{};
    std::copy_n(sent_packets_[index].data(),
                sizeof(wire),
                reinterpret_cast<uint8_t*>(&wire));
    return DecodedHeader{
        .opcode = wire.opcode,
        .reserved = wire.reserved,
        .session_id = wire.sessionId,
        .payload_len = wire.payloadLen,
        .src_hub = wire.srcHub,
        .dst_hub = wire.dstHub,
    };
  }

  DecodedDataHeader data_header(size_t index) const {
    DeviceMessageDataHeader wire{};
    std::copy_n(sent_packets_[index].data() + sizeof(DeviceMessageHeader),
                sizeof(wire),
                reinterpret_cast<uint8_t*>(&wire));
    return DecodedDataHeader{
        .message_type = wire.messageType,
        .permissions = wire.permissions,
    };
  }

  uint8_t session_closed_reason(size_t index) const {
    DeviceMessageSessionClosedPayload wire{};
    std::copy_n(sent_packets_[index].data() + sizeof(DeviceMessageHeader),
                sizeof(wire),
                reinterpret_cast<uint8_t*>(&wire));
    return wire.reason;
  }

  pw::allocator::test::AllocatorForTest<kAllocatorBufferSize> allocator_;
  pw::Vector<PacketBuffer, kMaxPackets> sent_packets_;
  NullTransport receiver_transport_;
  MessageRouterWithStorage<4, 8> receiver_router_;
  MessageProxy receiver_proxy_{receiver_transport_, receiver_router_};
  DeviceLink link_{
      DeviceLink::PeerRole::Primary,
      kLocalHub,
      [this](pw::ConstByteSpan packet) { return RecordAndForward(packet); },
      allocator_};
};

TEST_F(DeviceLinkTest, HubRegistrationAndUnregistrationAreRelayed) {
  EXPECT_EQ(link_.getPeerRole(), DeviceLink::PeerRole::Primary);

  MessageHubInfo info = {
      .id = kLocalHub,
      .name = "PrimaryHub",
      .sharedDataCapabilities = {},
  };
  link_.onHubRegistered(info);

  ASSERT_EQ(packet_count(), 1u);
  EXPECT_EQ(packet_header(0).opcode,
            static_cast<uint8_t>(MessageProxyTransport::Opcode::RegisterHub));
  EXPECT_EQ(packet_header(0).src_hub, kLocalHub);
  EXPECT_NE(receiver_proxy_.getHubById(kLocalHub), nullptr);

  link_.onHubUnregistered(kLocalHub);
  ASSERT_EQ(packet_count(), 2u);
  EXPECT_EQ(packet_header(1).opcode,
            static_cast<uint8_t>(MessageProxyTransport::Opcode::UnregisterHub));
  EXPECT_EQ(packet_header(1).src_hub, kLocalHub);
  EXPECT_EQ(receiver_proxy_.getHubById(kLocalHub), nullptr);
}

TEST_F(DeviceLinkTest, BridgedHubRegistrationAndUnregistrationUseHubId) {
  MessageHubInfo local_hub = {
      .id = kLocalHub,
      .name = "PrimaryHub",
      .sharedDataCapabilities = {},
  };
  MessageHubInfo bridged_hub = {
      .id = kBridgedHub,
      .name = "BridgedHub",
      .sharedDataCapabilities = {},
  };
  link_.onHubRegistered(local_hub);
  link_.onHubRegistered(bridged_hub);

  ASSERT_EQ(packet_count(), 2u);
  EXPECT_EQ(packet_header(1).opcode,
            static_cast<uint8_t>(MessageProxyTransport::Opcode::RegisterHub));
  EXPECT_EQ(packet_header(1).src_hub, kBridgedHub);
  EXPECT_NE(receiver_proxy_.getHubById(kLocalHub), nullptr);
  EXPECT_NE(receiver_proxy_.getHubById(kBridgedHub), nullptr);

  // An endpoint announced for the bridged hub must resolve against kBridgedHub.
  EndpointInfo endpoint = MakeEndpoint(0x30, "BridgedEndpoint");
  link_.onEndpointRegistered(kBridgedHub, endpoint);
  link_.onEndpointReady(kBridgedHub, endpoint.id);
  auto received = receiver_router_.getEndpointInfo(kBridgedHub, endpoint.id);
  ASSERT_TRUE(received.has_value());
  EXPECT_STREQ(received->name, "BridgedEndpoint");

  // Unregistering the bridged hub must leave kLocalHub intact on the peer.
  link_.onHubUnregistered(kBridgedHub);
  ASSERT_EQ(packet_count(), 5u);
  EXPECT_EQ(packet_header(4).opcode,
            static_cast<uint8_t>(MessageProxyTransport::Opcode::UnregisterHub));
  EXPECT_EQ(packet_header(4).src_hub, kBridgedHub);
  EXPECT_EQ(receiver_proxy_.getHubById(kBridgedHub), nullptr);
  EXPECT_NE(receiver_proxy_.getHubById(kLocalHub), nullptr);
}

TEST_F(DeviceLinkTest, EndpointSupportsMultipleServicesAndReadyCommit) {
  MessageHubInfo hub = {
      .id = kLocalHub,
      .name = "PrimaryHub",
      .sharedDataCapabilities = {},
  };
  link_.onHubRegistered(hub);
  sent_packets_.clear();

  EndpointInfo endpoint = MakeEndpoint(0x20, "MessageProxyServer");
  ServiceInfo service_a("service.alpha", 1, 0, RpcFormat::CUSTOM);
  ServiceInfo service_b("service.beta", 2, 1, RpcFormat::PW_RPC_PROTOBUF);

  link_.onEndpointRegistered(kLocalHub, endpoint);
  ASSERT_EQ(packet_count(), 1u);
  EXPECT_EQ(
      packet_header(0).opcode,
      static_cast<uint8_t>(MessageProxyTransport::Opcode::RegisterEndpoint));

  // Endpoint is staged on the receiver but not committed to MessageRouter until
  // onEndpointReady arrives.
  EXPECT_FALSE(
      receiver_router_.getEndpointForService(kLocalHub, "service.alpha")
          .has_value());

  link_.onEndpointService(kLocalHub, endpoint.id, service_a);
  link_.onEndpointService(kLocalHub, endpoint.id, service_b);
  ASSERT_EQ(packet_count(), 3u);
  EXPECT_EQ(
      packet_header(1).opcode,
      static_cast<uint8_t>(MessageProxyTransport::Opcode::EndpointService));
  EXPECT_EQ(
      packet_header(2).opcode,
      static_cast<uint8_t>(MessageProxyTransport::Opcode::EndpointService));

  link_.onEndpointReady(kLocalHub, endpoint.id);
  ASSERT_EQ(packet_count(), 4u);
  EXPECT_EQ(packet_header(3).opcode,
            static_cast<uint8_t>(MessageProxyTransport::Opcode::EndpointReady));

  auto found_a =
      receiver_router_.getEndpointForService(kLocalHub, "service.alpha");
  ASSERT_TRUE(found_a.has_value());
  EXPECT_EQ(found_a->endpointId, endpoint.id);

  auto found_b =
      receiver_router_.getEndpointForService(kLocalHub, "service.beta");
  ASSERT_TRUE(found_b.has_value());
  EXPECT_EQ(found_b->endpointId, endpoint.id);

  link_.onEndpointUnregistered(kLocalHub, endpoint.id);
  ASSERT_EQ(packet_count(), 5u);
  EXPECT_EQ(
      packet_header(4).opcode,
      static_cast<uint8_t>(MessageProxyTransport::Opcode::UnregisterEndpoint));
  EXPECT_FALSE(
      receiver_router_.getEndpointInfo(kLocalHub, endpoint.id).has_value());
}

TEST_F(DeviceLinkTest, ServicelessEndpointIsRegisteredOnReady) {
  MessageHubInfo hub = {
      .id = kLocalHub,
      .name = "PrimaryHub",
      .sharedDataCapabilities = {},
  };
  link_.onHubRegistered(hub);
  sent_packets_.clear();

  EndpointInfo client = MakeEndpoint(0x10, "MessageProxyClient");
  link_.onEndpointRegistered(kLocalHub, client);
  link_.onEndpointReady(kLocalHub, client.id);

  ASSERT_EQ(packet_count(), 2u);
  auto received = receiver_router_.getEndpointInfo(kLocalHub, client.id);
  ASSERT_TRUE(received.has_value());
  EXPECT_STREQ(received->name, "MessageProxyClient");
}

TEST_F(DeviceLinkTest, SessionOpenUsesInitiatorHubFromSession) {
  MessageHubInfo bridged_hub = {
      .id = kBridgedHub,
      .name = "BridgedHub",
      .sharedDataCapabilities = {},
  };
  link_.onHubRegistered(bridged_hub);
  link_.onEndpointRegistered(kBridgedHub, MakeEndpoint(0x10, "BridgedClient"));
  link_.onEndpointReady(kBridgedHub, 0x10);

  RecordingHubCallback remote_callback(MakeEndpoint(0x20, "RemoteServer"));
  MessageHubInfo remote_hub_info = {
      .id = kRemoteHub,
      .name = "RemoteHub",
      .sharedDataCapabilities = {},
  };
  std::optional<MessageHub> remote_hub = receiver_router_.registerMessageHub(
      remote_hub_info, pw::IntrusivePtr<MessageHubCallback>(&remote_callback));
  ASSERT_TRUE(remote_hub.has_value());
  sent_packets_.clear();

  Session session(/*initSessionId=*/0x8001,
                  Endpoint(kBridgedHub, 0x10),
                  Endpoint(kRemoteHub, 0x20),
                  nullptr);

  link_.onSessionOpenRequest(kRemoteHub, session);

  ASSERT_EQ(packet_count(), 1u);
  EXPECT_EQ(
      packet_header(0).opcode,
      static_cast<uint8_t>(MessageProxyTransport::Opcode::SessionOpenRequest));
  EXPECT_EQ(packet_header(0).src_hub, kBridgedHub);
  EXPECT_EQ(packet_header(0).dst_hub, kRemoteHub);
  EXPECT_EQ(packet_header(0).session_id, 0x8001);

  EXPECT_EQ(remote_callback.open_request_count, 1u);
  EXPECT_EQ(remote_callback.last_open_request.sessionId, 0x8001);
  EXPECT_EQ(remote_callback.last_open_request.initiator.messageHubId,
            kBridgedHub);
  EXPECT_EQ(remote_callback.last_open_request.initiator.endpointId, 0x10u);
  EXPECT_EQ(remote_callback.last_open_request.peer.messageHubId, kRemoteHub);
  EXPECT_EQ(remote_callback.last_open_request.peer.endpointId, 0x20u);
}

TEST_F(DeviceLinkTest, SessionOpenedAndClosedAndDataCarryCorrectPayloads) {
  MessageHubInfo local_hub = {
      .id = kLocalHub,
      .name = "PrimaryHub",
      .sharedDataCapabilities = {},
  };
  link_.onHubRegistered(local_hub);
  link_.onEndpointRegistered(kLocalHub, MakeEndpoint(0x10, "LocalEndpoint"));
  link_.onEndpointReady(kLocalHub, 0x10);

  RecordingHubCallback remote_callback(MakeEndpoint(0x20, "RemoteEndpoint"));
  MessageHubInfo remote_hub_info = {
      .id = kRemoteHub,
      .name = "RemoteHub",
      .sharedDataCapabilities = {},
  };
  std::optional<MessageHub> remote_hub = receiver_router_.registerMessageHub(
      remote_hub_info, pw::IntrusivePtr<MessageHubCallback>(&remote_callback));
  ASSERT_TRUE(remote_hub.has_value());

  // Open a pending session from kRemoteHub -> kLocalHub on the receiver router.
  const SessionId session_id = remote_hub->openSession(
      /*fromEndpointId=*/0x20, kLocalHub, /*toEndpointId=*/0x10);
  ASSERT_NE(session_id, SESSION_ID_INVALID);
  sent_packets_.clear();

  link_.onSessionOpened(kRemoteHub, session_id);
  ASSERT_EQ(packet_count(), 1u);
  EXPECT_EQ(packet_header(0).opcode,
            static_cast<uint8_t>(MessageProxyTransport::Opcode::SessionOpened));
  EXPECT_EQ(packet_header(0).src_hub, kLocalHub);
  EXPECT_EQ(packet_header(0).dst_hub, kRemoteHub);
  EXPECT_EQ(packet_header(0).session_id, session_id);
  EXPECT_EQ(remote_callback.opened_count, 1u);
  EXPECT_EQ(remote_callback.last_opened_session_id, session_id);

  const uint8_t payload[] = {0xde, 0xad, 0xbe, 0xef};
  constexpr uint32_t kMessageType = 0x12345678;
  constexpr uint32_t kPermissions = 0x00000005;
  EXPECT_TRUE(link_.sendMessage(kRemoteHub,
                                session_id,
                                payload,
                                sizeof(payload),
                                kMessageType,
                                kPermissions));
  ASSERT_EQ(packet_count(), 2u);
  EXPECT_EQ(packet_header(1).opcode,
            static_cast<uint8_t>(MessageProxyTransport::Opcode::Data));
  EXPECT_EQ(packet_header(1).src_hub, kLocalHub);
  EXPECT_EQ(packet_header(1).dst_hub, kRemoteHub);
  EXPECT_EQ(packet_header(1).session_id, session_id);
  EXPECT_EQ(packet_header(1).payload_len,
            sizeof(DeviceMessageDataHeader) + sizeof(payload));
  ASSERT_EQ(packet(1).size(),
            sizeof(DeviceMessageHeader) + sizeof(DeviceMessageDataHeader) +
                sizeof(payload));
  const DecodedDataHeader decoded_data = data_header(1);
  EXPECT_EQ(decoded_data.message_type, kMessageType);
  EXPECT_EQ(decoded_data.permissions, kPermissions);
  const uint8_t* wire_payload = packet(1).data() + sizeof(DeviceMessageHeader) +
                                sizeof(DeviceMessageDataHeader);
  for (size_t i = 0; i < sizeof(payload); ++i) {
    EXPECT_EQ(wire_payload[i], payload[i]);
  }
  EXPECT_EQ(remote_callback.received_messages, 1u);
  EXPECT_EQ(remote_callback.last_message_type, kMessageType);
  EXPECT_EQ(remote_callback.last_message_permissions, kPermissions);
  EXPECT_EQ(remote_callback.last_message_session_id, session_id);
  ASSERT_EQ(remote_callback.last_payload.size(), sizeof(payload));
  for (size_t i = 0; i < sizeof(payload); ++i) {
    EXPECT_EQ(remote_callback.last_payload[i], payload[i]);
  }

  link_.onSessionClosed(
      kRemoteHub, session_id, Reason::CLOSE_ENDPOINT_SESSION_REQUESTED);
  ASSERT_EQ(packet_count(), 3u);
  EXPECT_EQ(packet_header(2).opcode,
            static_cast<uint8_t>(MessageProxyTransport::Opcode::SessionClosed));
  EXPECT_EQ(packet_header(2).src_hub, kLocalHub);
  EXPECT_EQ(packet_header(2).dst_hub, kRemoteHub);
  EXPECT_EQ(packet_header(2).session_id, session_id);
  EXPECT_EQ(packet_header(2).payload_len,
            sizeof(DeviceMessageSessionClosedPayload));
  ASSERT_EQ(
      packet(2).size(),
      sizeof(DeviceMessageHeader) + sizeof(DeviceMessageSessionClosedPayload));
  EXPECT_EQ(session_closed_reason(2),
            static_cast<uint8_t>(Reason::CLOSE_ENDPOINT_SESSION_REQUESTED));
  EXPECT_EQ(remote_callback.closed_count, 1u);
  EXPECT_EQ(remote_callback.last_closed_session_id, session_id);
  EXPECT_EQ(remote_callback.last_close_reason,
            Reason::CLOSE_ENDPOINT_SESSION_REQUESTED);
}

TEST_F(DeviceLinkTest, SendMessageRejectsNullDataWithNonZeroSize) {
  EXPECT_FALSE(link_.sendMessage(kRemoteHub,
                                 /*session_id=*/7,
                                 /*data=*/nullptr,
                                 /*size=*/4,
                                 /*message_type=*/1,
                                 /*permissions=*/0));
  EXPECT_EQ(packet_count(), 0u);
}

TEST_F(DeviceLinkTest, SendMessageRejectsNonNullDataWithZeroSize) {
  const uint8_t payload[] = {0x01};
  EXPECT_FALSE(link_.sendMessage(kRemoteHub,
                                 /*session_id=*/7,
                                 payload,
                                 /*size=*/0,
                                 /*message_type=*/1,
                                 /*permissions=*/0));
  EXPECT_EQ(packet_count(), 0u);
  EXPECT_EQ(allocator_.metrics().num_allocations.value(), 0u);
}

TEST_F(DeviceLinkTest, SendMessageAllowsNullDataWithZeroSize) {
  // Wire-only check: CHRE's MessageProxy::sendMessage treats zero-byte
  // MakeUnique<std::byte[]>(0) allocations as OOM on the receiving side.
  DeviceLink wire_only_link(
      DeviceLink::PeerRole::Primary,
      kLocalHub,
      [this](pw::ConstByteSpan packet) { return RecordPacket(packet); },
      allocator_);
  constexpr uint32_t kMessageType = 42;
  constexpr uint32_t kPermissions = 3;
  EXPECT_TRUE(wire_only_link.sendMessage(kRemoteHub,
                                         /*session_id=*/7,
                                         /*data=*/nullptr,
                                         /*size=*/0,
                                         kMessageType,
                                         kPermissions));
  ASSERT_EQ(packet_count(), 1u);
  EXPECT_EQ(packet_header(0).opcode,
            static_cast<uint8_t>(MessageProxyTransport::Opcode::Data));
  EXPECT_EQ(packet_header(0).payload_len, sizeof(DeviceMessageDataHeader));
  const DecodedDataHeader decoded_data = data_header(0);
  EXPECT_EQ(decoded_data.message_type, kMessageType);
  EXPECT_EQ(decoded_data.permissions, kPermissions);
}

TEST_F(DeviceLinkTest, NullTxByteSenderDropsPacketsWithoutAllocating) {
  DeviceLink unconfigured_link(DeviceLink::PeerRole::Secondary,
                               kLocalHub,
                               DeviceLink::TxByteSender{},
                               allocator_);
  const uint8_t payload[] = {0x01, 0x02};
  EXPECT_FALSE(unconfigured_link.sendMessage(kRemoteHub,
                                             /*session_id=*/1,
                                             payload,
                                             sizeof(payload),
                                             /*message_type=*/0,
                                             /*permissions=*/0));

  MessageHubInfo hub = {
      .id = kLocalHub,
      .name = "PrimaryHub",
      .sharedDataCapabilities = {},
  };
  unconfigured_link.onHubRegistered(hub);
  unconfigured_link.onSessionClosed(
      kRemoteHub, /*session_id=*/1, Reason::CLOSE_ENDPOINT_SESSION_REQUESTED);
  EXPECT_EQ(allocator_.metrics().num_allocations.value(), 0u);
  EXPECT_EQ(allocator_.metrics().allocated_bytes.value(), 0u);
}

TEST_F(DeviceLinkTest, TxByteSenderFailureIsPropagatedAndBuffersAreFreed) {
  size_t tx_calls = 0;
  DeviceLink failing_link(
      DeviceLink::PeerRole::Primary,
      kLocalHub,
      [&tx_calls](pw::ConstByteSpan packet) {
        EXPECT_GT(packet.size(), 0u);
        ++tx_calls;
        return false;
      },
      allocator_);

  const uint8_t payload[] = {0xaa, 0xbb};
  EXPECT_FALSE(failing_link.sendMessage(kRemoteHub,
                                        /*session_id=*/3,
                                        payload,
                                        sizeof(payload),
                                        /*message_type=*/0,
                                        /*permissions=*/0));
  EXPECT_EQ(tx_calls, 1u);

  MessageHubInfo hub = {
      .id = kLocalHub,
      .name = "PrimaryHub",
      .sharedDataCapabilities = {},
  };
  failing_link.onHubRegistered(hub);
  EXPECT_EQ(tx_calls, 2u);
  EXPECT_EQ(allocator_.metrics().allocated_bytes.value(), 0u);
}

TEST_F(DeviceLinkTest, AllocatorExhaustionDropsPacketsWithoutCallingTxSender) {
  allocator_.Exhaust();

  const uint8_t payload[] = {0xca, 0xfe};
  EXPECT_FALSE(link_.sendMessage(kRemoteHub,
                                 /*session_id=*/5,
                                 payload,
                                 sizeof(payload),
                                 /*message_type=*/0,
                                 /*permissions=*/0));

  MessageHubInfo hub = {
      .id = kLocalHub,
      .name = "PrimaryHub",
      .sharedDataCapabilities = {},
  };
  link_.onHubRegistered(hub);
  EXPECT_EQ(packet_count(), 0u);
}

}  // namespace
}  // namespace pw::chre
