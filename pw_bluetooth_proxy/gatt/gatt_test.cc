// Copyright 2025 The Pigweed Authors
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

#include "pw_bluetooth_proxy/gatt/gatt.h"

#include <pw_bluetooth/l2cap_frames.emb.h>

#include <atomic>
#include <chrono>

#include "pw_allocator/libc_allocator.h"
#include "pw_allocator/testing.h"
#include "pw_assert/check.h"
#include "pw_chrono/system_clock.h"
#include "pw_containers/vector.h"
#include "pw_multibuf/multibuf.h"
#include "pw_multibuf/simple_allocator.h"
#include "pw_span/cast.h"
#include "pw_span/span.h"
#include "pw_sync/no_lock.h"
#include "pw_sync/thread_notification.h"
#include "pw_sync/timed_thread_notification.h"
#include "pw_thread/test_thread_context.h"
#include "pw_thread/thread.h"
#include "pw_unit_test/framework.h"

namespace pw::bluetooth::proxy::gatt {

namespace {

constexpr size_t kMultiBufAllocatorCapacity = 500;
constexpr ConnectionHandle kConnectionHandle1{0x0001};
constexpr ConnectionHandle kConnectionHandle2{0x0002};
constexpr AttributeHandle kAttributeHandle1{0x0001};
constexpr AttributeHandle kAttributeHandle2{0x0002};
constexpr uint16_t kAttFixedChannelId =
    static_cast<uint16_t>(emboss::L2capFixedCid::LE_U_ATTRIBUTE_PROTOCOL);

using SpanReceiveFunction = L2capChannelManagerInterface::SpanReceiveFunction;

class FakeChannel final : public ChannelProxy {
 public:
  FakeChannel(Function<StatusWithMultiBuf(multibuf::MultiBuf&&)> write_cb,
              std::atomic<size_t>& live_channels)
      : write_cb_(std::move(write_cb)), live_channels_(live_channels) {
    live_channels_.fetch_add(1, std::memory_order_relaxed);
  }

  ~FakeChannel() override {
    live_channels_.fetch_sub(1, std::memory_order_relaxed);
  }

 private:
  StatusWithMultiBuf DoWrite(multibuf::MultiBuf&& buf) override {
    return write_cb_(std::move(buf));
  }
  Status DoIsWriteAvailable() override { return Status::Unimplemented(); }
  Status DoSendAdditionalRxCredits(uint16_t) override {
    return Status::Unimplemented();
  }

  Function<StatusWithMultiBuf(multibuf::MultiBuf&&)> write_cb_;
  std::atomic<size_t>& live_channels_;
};

struct Notification {
  ConnectionHandle connection_handle;
  AttributeHandle value_handle;
  multibuf::MultiBuf value;
};

class FakeClientDelegate final : public Client::Delegate {
 public:
  const Vector<Notification>& notifications() const { return notifications_; }
  const Vector<std::pair<Error, ConnectionHandle>>& errors() const {
    return errors_;
  }

 private:
  void DoHandleNotification(ConnectionHandle connection_handle,
                            AttributeHandle value_handle,
                            multibuf::MultiBuf&& value) override {
    notifications_.push_back(
        {connection_handle, value_handle, std::move(value)});
  }

  void DoHandleError(Error error, ConnectionHandle connection_handle) override {
    errors_.emplace_back(error, connection_handle);
  }

  Vector<Notification, 15> notifications_;
  Vector<std::pair<Error, ConnectionHandle>, 10> errors_;
};

class FakeServerDelegate final : public Server::Delegate {
 public:
  struct WriteWithoutResponse {
    ConnectionHandle connection_handle;
    AttributeHandle value_handle;
    multibuf::MultiBuf value;
  };

  FakeServerDelegate() = default;

  FakeServerDelegate(Function<void(ConnectionHandle)> write_available_fn)
      : write_available_fn_(std::move(write_available_fn)) {}

  const Vector<WriteWithoutResponse>& write_without_responses() {
    return write_without_responses_;
  }

 private:
  void DoHandleWriteWithoutResponse(ConnectionHandle connection_handle,
                                    AttributeHandle value_handle,
                                    multibuf::MultiBuf&& value) override {
    write_without_responses_.emplace_back(WriteWithoutResponse{
        connection_handle, value_handle, std::move(value)});
  }

  void DoHandleWriteAvailable(ConnectionHandle connection_handle) override {
    if (write_available_fn_) {
      write_available_fn_(connection_handle);
    }
  }

  void DoHandleError(Error /*error*/,
                     ConnectionHandle /*connection_handle*/) override {}

  Function<void(ConnectionHandle)> write_available_fn_;
  Vector<WriteWithoutResponse, 15> write_without_responses_;
};

class GattTest : public ::testing::Test, public L2capChannelManagerInterface {
 public:
  void SetUp() override {
    gatt_.emplace(*this, allocator_, multibuf_allocator_);
  }

  Gatt& gatt() { return gatt_.value(); }

  Vector<SpanReceiveFunction>& receive_from_controller_functions() {
    return payload_from_controller_fns_;
  }

  Vector<SpanReceiveFunction>& receive_from_host_functions() {
    return payload_from_host_fns_;
  }

  bool ReceiveFromController(span<std::byte> payload) {
    PW_CHECK(!payload_from_controller_fns_.empty());
    return payload_from_controller_fns_[0](
        payload, kConnectionHandle1, kAttFixedChannelId, kAttFixedChannelId);
  }

  bool ReceiveFromHost(span<std::byte> payload) {
    PW_CHECK(!payload_from_host_fns_.empty());
    return payload_from_host_fns_[0](
        payload, kConnectionHandle1, kAttFixedChannelId, kAttFixedChannelId);
  }

  const Vector<ChannelEventCallback>& event_callbacks() const {
    return event_callbacks_;
  }

  void SendEvent(L2capChannelEvent event) {
    PW_CHECK(!event_callbacks_.empty());
    event_callbacks_[0](event);
  }

  void set_intercept_channel_status(Status status) {
    intercept_channel_status_ = status;
  }

  multibuf::MultiBufAllocator& multibuf_allocator() {
    return multibuf_allocator_;
  }

  auto& allocator() { return allocator_; }

  const Vector<multibuf::MultiBuf>& write_buffers() const {
    return write_buffers_;
  }

  void set_simulate_channel_write_failures(bool enable) {
    simulate_channel_write_failures_ = enable;
  }

  void set_intercept_channel_hook(
      Function<Status(ConnectionHandle, ChannelEventCallback&)> hook) {
    intercept_channel_hook_ = std::move(hook);
  }

  size_t live_channels() const {
    return live_channels_.load(std::memory_order_relaxed);
  }

 private:
  Result<UniquePtr<ChannelProxy>> DoInterceptCreditBasedFlowControlChannel(
      ConnectionHandle,
      ConnectionOrientedChannelConfig,
      ConnectionOrientedChannelConfig,
      Function<void(multibuf::MultiBuf&& payload)>&&,
      ChannelEventCallback&&) override {
    return Status::Unimplemented();
  }

  Result<UniquePtr<ChannelProxy>> DoInterceptBasicModeChannel(
      BasicModeChannelConfig config,
      BufferReceiveFunction&& payload_from_controller_fn,
      BufferReceiveFunction&& payload_from_host_fn,
      ChannelEventCallback&& event_fn) override {
    if (!intercept_channel_status_.ok()) {
      return intercept_channel_status_;
    }

    EXPECT_EQ(
        config.local_channel_id,
        static_cast<uint16_t>(emboss::L2capFixedCid::LE_U_ATTRIBUTE_PROTOCOL));
    EXPECT_EQ(
        config.remote_channel_id,
        static_cast<uint16_t>(emboss::L2capFixedCid::LE_U_ATTRIBUTE_PROTOCOL));
    EXPECT_EQ(config.transport, AclTransportType::kLe);

    auto write_cb = [this](multibuf::MultiBuf&& buf) -> StatusWithMultiBuf {
      if (simulate_channel_write_failures_) {
        return {Status::Unavailable(), std::move(buf)};
      }
      write_buffers_.emplace_back(std::move(buf));
      return {OkStatus()};
    };

    if (intercept_channel_hook_) {
      if (Status status =
              intercept_channel_hook_(config.connection_handle, event_fn);
          !status.ok()) {
        return status;
      }
    }

    UniquePtr<ChannelProxy> channel =
        allocator_.MakeUnique<FakeChannel>(std::move(write_cb), live_channels_);
    PW_CHECK(channel != nullptr);
    payload_from_controller_fns_.emplace_back(
        std::move(std::get<SpanReceiveFunction>(payload_from_controller_fn)));
    payload_from_host_fns_.emplace_back(
        std::move(std::get<SpanReceiveFunction>(payload_from_host_fn)));
    event_callbacks_.emplace_back(std::move(event_fn));
    return channel;
  }

  allocator::test::AllocatorForTest<1000> allocator_;
  std::atomic<size_t> live_channels_{0};

  // Use libc allocators so msan can detect use after frees.
  std::array<std::byte, kMultiBufAllocatorCapacity> packet_buffer_{};
  pw::multibuf::SimpleAllocator multibuf_allocator_{
      /*data_area=*/packet_buffer_,
      /*metadata_alloc=*/allocator::GetLibCAllocator()};

  std::optional<Gatt> gatt_;
  Vector<SpanReceiveFunction, 10> payload_from_controller_fns_;
  Vector<SpanReceiveFunction, 10> payload_from_host_fns_;
  Vector<ChannelEventCallback, 10> event_callbacks_;
  Vector<multibuf::MultiBuf, 15> write_buffers_;
  Status intercept_channel_status_ = OkStatus();
  bool simulate_channel_write_failures_ = false;
  Function<Status(ConnectionHandle, ChannelEventCallback&)>
      intercept_channel_hook_;
};

TEST_F(
    GattTest,
    Receive2NotificationsForMatchingHandleAndIgnore1NotificationForOtherHandle) {
  FakeClientDelegate delegate;

  Result<Client> client = gatt().CreateClient(kConnectionHandle1, delegate);
  PW_TEST_ASSERT_OK(client);
  ASSERT_EQ(receive_from_controller_functions().size(), 1u);

  PW_TEST_ASSERT_OK(client->InterceptNotification(kAttributeHandle1));

  std::array<std::byte, 1> expected_value_0 = {std::byte{0x08}};
  std::array<std::byte, 4> att_packet_0 = {
      std::byte{0x1b},  // opcode (notification)
      std::byte{0x01},
      std::byte{0x00},     // handle
      expected_value_0[0]  // value
  };
  EXPECT_TRUE(ReceiveFromController(att_packet_0));
  ASSERT_EQ(delegate.notifications().size(), 1u);
  EXPECT_EQ(delegate.notifications()[0].connection_handle, kConnectionHandle1);
  EXPECT_EQ(delegate.notifications()[0].value_handle, kAttributeHandle1);

  ConstByteSpan value_0 =
      delegate.notifications()[0].value.ContiguousSpan().value();
  EXPECT_TRUE(std::equal(value_0.begin(),
                         value_0.end(),
                         expected_value_0.begin(),
                         expected_value_0.end()));

  std::array<std::byte, 2> expected_value_1 = {std::byte{0x09},
                                               std::byte{0x0a}};
  std::array<std::byte, 5> att_packet_1 = {
      std::byte{0x1b},  // opcode (notification)
      std::byte{0x01},
      std::byte{0x00},  // handle
      expected_value_1[0],
      expected_value_1[1]  // value
  };
  EXPECT_TRUE(ReceiveFromController(att_packet_1));
  ASSERT_EQ(delegate.notifications().size(), 2u);
  EXPECT_EQ(delegate.notifications()[1].connection_handle, kConnectionHandle1);
  EXPECT_EQ(delegate.notifications()[1].value_handle, kAttributeHandle1);

  ConstByteSpan value_1 =
      delegate.notifications()[1].value.ContiguousSpan().value();
  EXPECT_TRUE(std::equal(value_1.begin(),
                         value_1.end(),
                         expected_value_1.begin(),
                         expected_value_1.end()));

  std::array<std::byte, 4> att_packet_2 = {
      std::byte{0x1b},  // opcode (notification)
      std::byte{0x09},
      std::byte{0x00},  // handle
      std::byte{0x99}   // value
  };
  EXPECT_FALSE(ReceiveFromController(att_packet_2));
  ASSERT_EQ(delegate.notifications().size(), 2u);
}

TEST_F(GattTest, IgnoreReceivingUnsupportedOpcode) {
  FakeClientDelegate delegate;
  Result<Client> client = gatt().CreateClient(kConnectionHandle1, delegate);
  PW_TEST_ASSERT_OK(client);
  ASSERT_EQ(receive_from_controller_functions().size(), 1u);
  PW_TEST_ASSERT_OK(client->InterceptNotification(kAttributeHandle1));

  std::array<std::byte, 1> expected_value = {std::byte{0x08}};
  std::array<std::byte, 4> att_packet = {
      std::byte{0x12},  // opcode (write request)
      std::byte{0x01},
      std::byte{0x00},   // handle
      expected_value[0]  // value
  };
  EXPECT_FALSE(ReceiveFromController(att_packet));
  ASSERT_EQ(delegate.notifications().size(), 0u);
}

TEST_F(GattTest, TwoClientsReceiveSameNotification) {
  FakeClientDelegate delegate_0;
  Result<Client> client_0 = gatt().CreateClient(kConnectionHandle1, delegate_0);
  PW_TEST_ASSERT_OK(client_0);
  ASSERT_EQ(receive_from_controller_functions().size(), 1u);
  PW_TEST_ASSERT_OK(client_0->InterceptNotification(kAttributeHandle1));

  FakeClientDelegate delegate_1;
  Result<Client> client_1 = gatt().CreateClient(kConnectionHandle1, delegate_1);
  PW_TEST_ASSERT_OK(client_1);
  ASSERT_EQ(receive_from_controller_functions().size(), 1u);
  PW_TEST_ASSERT_OK(client_1->InterceptNotification(kAttributeHandle1));

  std::array<std::byte, 1> expected_value_0 = {std::byte{0x08}};
  std::array<std::byte, 4> att_packet_0 = {
      std::byte{0x1b},  // opcode (notification)
      std::byte{0x01},
      std::byte{0x00},     // handle
      expected_value_0[0]  // value
  };
  EXPECT_TRUE(ReceiveFromController(att_packet_0));
  ASSERT_EQ(delegate_0.notifications().size(), 1u);
  EXPECT_EQ(delegate_0.notifications()[0].connection_handle,
            kConnectionHandle1);
  EXPECT_EQ(delegate_0.notifications()[0].value_handle, kAttributeHandle1);
  ASSERT_EQ(delegate_1.notifications().size(), 1u);
  EXPECT_EQ(delegate_1.notifications()[0].connection_handle,
            kConnectionHandle1);
  EXPECT_EQ(delegate_1.notifications()[0].value_handle, kAttributeHandle1);
}

TEST_F(GattTest, PayloadFromHostIgnored) {
  FakeClientDelegate delegate;
  Result<Client> client = gatt().CreateClient(kConnectionHandle1, delegate);
  PW_TEST_ASSERT_OK(client);
  ASSERT_EQ(receive_from_host_functions().size(), 1u);
  PW_TEST_ASSERT_OK(client->InterceptNotification(kAttributeHandle1));

  std::array<std::byte, 1> expected_value_0 = {std::byte{0x08}};
  std::array<std::byte, 4> att_packet_0 = {
      std::byte{0x1b},  // opcode (notification)
      std::byte{0x01},
      std::byte{0x00},     // handle
      expected_value_0[0]  // value
  };
  EXPECT_FALSE(ReceiveFromHost(att_packet_0));
  ASSERT_EQ(delegate.notifications().size(), 0u);
}

TEST_F(GattTest, CancelInterceptNotification) {
  FakeClientDelegate delegate;
  Result<Client> client = gatt().CreateClient(kConnectionHandle1, delegate);
  PW_TEST_ASSERT_OK(client);

  PW_TEST_ASSERT_OK(client->InterceptNotification(kAttributeHandle1));

  std::array<std::byte, 1> expected_value_0 = {std::byte{0x08}};
  std::array<std::byte, 4> att_packet_0 = {
      std::byte{0x1b},  // opcode (notification)
      std::byte{0x01},
      std::byte{0x00},     // handle
      expected_value_0[0]  // value
  };
  EXPECT_TRUE(ReceiveFromController(att_packet_0));
  ASSERT_EQ(delegate.notifications().size(), 1u);
  EXPECT_EQ(delegate.notifications()[0].connection_handle, kConnectionHandle1);
  EXPECT_EQ(delegate.notifications()[0].value_handle, kAttributeHandle1);

  ConstByteSpan value_0 =
      delegate.notifications()[0].value.ContiguousSpan().value();
  EXPECT_TRUE(std::equal(value_0.begin(),
                         value_0.end(),
                         expected_value_0.begin(),
                         expected_value_0.end()));

  PW_TEST_ASSERT_OK(client->CancelInterceptNotification(kAttributeHandle1));

  std::array<std::byte, 2> expected_value_1 = {std::byte{0x09},
                                               std::byte{0x0a}};
  std::array<std::byte, 5> att_packet_1 = {
      std::byte{0x1b},  // opcode (notification)
      std::byte{0x01},
      std::byte{0x00},  // handle
      expected_value_1[0],
      expected_value_1[1]  // value
  };
  EXPECT_FALSE(ReceiveFromController(att_packet_1));
  ASSERT_EQ(delegate.notifications().size(), 1u);
}

TEST_F(GattTest, CloseClient) {
  FakeClientDelegate delegate;
  Result<Client> client = gatt().CreateClient(kConnectionHandle1, delegate);
  PW_TEST_ASSERT_OK(client);

  PW_TEST_ASSERT_OK(client->InterceptNotification(kAttributeHandle1));
  client->Close();
  EXPECT_EQ(delegate.errors().size(), 1u);
  client->Close();  // Should be no-op
  EXPECT_EQ(delegate.errors().size(), 1u);

  std::array<std::byte, 1> expected_value_0 = {std::byte{0x08}};
  std::array<std::byte, 4> att_packet_0 = {
      std::byte{0x1b},  // opcode (notification)
      std::byte{0x01},
      std::byte{0x00},     // handle
      expected_value_0[0]  // value
  };
  EXPECT_FALSE(ReceiveFromController(att_packet_0));
  ASSERT_EQ(delegate.notifications().size(), 0u);
}

TEST_F(GattTest, MovingIntoClientClosesClient) {
  FakeClientDelegate delegate;
  Result<Client> result = gatt().CreateClient(kConnectionHandle1, delegate);
  PW_TEST_ASSERT_OK(result);
  Client client = std::move(result.value());

  PW_TEST_ASSERT_OK(client.InterceptNotification(kAttributeHandle1));
  Client client2;
  client = std::move(client2);
  EXPECT_EQ(delegate.errors().size(), 1u);

  std::array<std::byte, 1> expected_value_0 = {std::byte{0x08}};
  std::array<std::byte, 4> att_packet_0 = {
      std::byte{0x1b},  // opcode (notification)
      std::byte{0x01},
      std::byte{0x00},     // handle
      expected_value_0[0]  // value
  };
  EXPECT_FALSE(ReceiveFromController(att_packet_0));
  ASSERT_EQ(delegate.notifications().size(), 0u);
}

TEST_F(GattTest, NotifyClientOnChannelClose) {
  FakeClientDelegate delegate;
  Result<Client> client = gatt().CreateClient(kConnectionHandle1, delegate);
  PW_TEST_ASSERT_OK(client);
  PW_TEST_ASSERT_OK(client->InterceptNotification(kAttributeHandle1));
  ASSERT_EQ(delegate.errors().size(), 0u);

  SendEvent(L2capChannelEvent::kChannelClosedByOther);
  ASSERT_EQ(delegate.errors().size(), 1u);
  EXPECT_EQ(delegate.errors()[0].first, Error::kDisconnection);
  EXPECT_EQ(delegate.errors()[0].second, kConnectionHandle1);
}

TEST_F(GattTest, NotifyClientOnReset) {
  FakeClientDelegate delegate;
  Result<Client> client = gatt().CreateClient(kConnectionHandle1, delegate);
  PW_TEST_ASSERT_OK(client);
  PW_TEST_ASSERT_OK(client->InterceptNotification(kAttributeHandle1));
  ASSERT_EQ(delegate.errors().size(), 0u);

  SendEvent(L2capChannelEvent::kReset);
  ASSERT_EQ(delegate.errors().size(), 1u);
  EXPECT_EQ(delegate.errors()[0].first, Error::kReset);
  EXPECT_EQ(delegate.errors()[0].second, kConnectionHandle1);
}

TEST_F(GattTest, IgnoreEmptyAttPacket) {
  FakeClientDelegate delegate;
  Result<Client> client = gatt().CreateClient(kConnectionHandle1, delegate);
  PW_TEST_ASSERT_OK(client);
  PW_TEST_ASSERT_OK(client->InterceptNotification(kAttributeHandle1));

  EXPECT_FALSE(ReceiveFromController(ByteSpan()));
  ASSERT_EQ(delegate.notifications().size(), 0u);
}

TEST_F(GattTest, IgnoreReceivedTooSmallAttNotificationPacket) {
  FakeClientDelegate delegate;
  Result<Client> client = gatt().CreateClient(kConnectionHandle1, delegate);
  PW_TEST_ASSERT_OK(client);
  PW_TEST_ASSERT_OK(client->InterceptNotification(kAttributeHandle1));

  std::array<std::byte, 2> invalid_att_packet = {
      std::byte{0x1b},  // opcode (notification)
      std::byte{0x01}   // truncated handle
  };
  EXPECT_FALSE(ReceiveFromController(invalid_att_packet));
  ASSERT_EQ(delegate.notifications().size(), 0u);
}

TEST_F(GattTest, InterceptNotificationOn2Connections) {
  FakeClientDelegate delegate_0;
  Result<Client> client_0 = gatt().CreateClient(kConnectionHandle1, delegate_0);
  PW_TEST_ASSERT_OK(client_0);
  PW_TEST_ASSERT_OK(client_0->InterceptNotification(kAttributeHandle1));

  FakeClientDelegate delegate_1;
  Result<Client> client_1 = gatt().CreateClient(kConnectionHandle2, delegate_1);
  PW_TEST_ASSERT_OK(client_1);
  PW_TEST_ASSERT_OK(client_1->InterceptNotification(kAttributeHandle2));

  std::array<std::byte, 1> expected_value_0 = {std::byte{0x08}};
  std::array<std::byte, 4> att_packet_0 = {
      std::byte{0x1b},  // opcode (notification)
      std::byte{0x01},
      std::byte{0x00},     // handle
      expected_value_0[0]  // value
  };
  EXPECT_TRUE(ReceiveFromController(att_packet_0));
  ASSERT_EQ(delegate_0.notifications().size(), 1u);
  EXPECT_EQ(delegate_0.notifications()[0].connection_handle,
            kConnectionHandle1);
  EXPECT_EQ(delegate_0.notifications()[0].value_handle, kAttributeHandle1);

  ConstByteSpan value_0 =
      delegate_0.notifications()[0].value.ContiguousSpan().value();
  EXPECT_TRUE(std::equal(value_0.begin(),
                         value_0.end(),
                         expected_value_0.begin(),
                         expected_value_0.end()));

  std::array<std::byte, 2> expected_value_1 = {std::byte{0x09},
                                               std::byte{0x0a}};
  std::array<std::byte, 5> att_packet_1 = {
      std::byte{0x1b},  // opcode (notification)
      std::byte{0x02},
      std::byte{0x00},  // handle
      expected_value_1[0],
      expected_value_1[1]  // value
  };
  EXPECT_TRUE(receive_from_controller_functions()[1](att_packet_1,
                                                     kConnectionHandle2,
                                                     kAttFixedChannelId,
                                                     kAttFixedChannelId));
  ASSERT_EQ(delegate_0.notifications().size(), 1u);
  ASSERT_EQ(delegate_1.notifications().size(), 1u);
  EXPECT_EQ(delegate_1.notifications()[0].connection_handle,
            kConnectionHandle2);
  EXPECT_EQ(delegate_1.notifications()[0].value_handle, kAttributeHandle2);
}

TEST_F(GattTest, InterceptBasicModeChannelReturnsError) {
  set_intercept_channel_status(Status::InvalidArgument());
  FakeClientDelegate delegate;
  Result<Client> client = gatt().CreateClient(kConnectionHandle1, delegate);
  EXPECT_EQ(client.status(), Status::Unavailable());
}

TEST_F(GattTest, ServerSendNotification) {
  FakeServerDelegate delegate;
  std::array<CharacteristicInfo, 1> characteristic_info = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, characteristic_info, delegate);
  PW_TEST_ASSERT_OK(server);

  std::array<std::byte, 2> payload = {std::byte{0x09}, std::byte{0x0a}};
  std::optional<multibuf::MultiBuf> value_buf =
      multibuf_allocator().AllocateContiguous(2);
  ASSERT_TRUE(value_buf.has_value());
  ASSERT_EQ(value_buf->CopyFrom(payload).status(), pw::OkStatus());

  StatusWithMultiBuf result =
      server->SendNotification(kAttributeHandle1, std::move(*value_buf));
  PW_TEST_ASSERT_OK(result.status);
  ASSERT_EQ(write_buffers().size(), 1u);
  std::array<uint8_t, 5> kExpectedPacket = {
      0x1b,  // opcode (ATT_HANDLE_VALUE_NTF)
      0x01,
      0x00,  // attribute handle
      0x09,
      0x0a,  // payload
  };
  auto contiguous = write_buffers()[0].ContiguousSpan();
  span<const uint8_t> actual_packet = span_cast<const uint8_t>(*contiguous);
  EXPECT_TRUE(std::equal(actual_packet.begin(),
                         actual_packet.end(),
                         kExpectedPacket.begin(),
                         kExpectedPacket.end()));
  server->Close();
}

TEST_F(GattTest, ServerSendNotificationForUnownedCharacteristicFails) {
  FakeServerDelegate delegate;
  std::array<CharacteristicInfo, 1> characteristic_info = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, characteristic_info, delegate);
  PW_TEST_ASSERT_OK(server);

  std::array<std::byte, 2> payload = {std::byte{0x09}, std::byte{0x0a}};
  std::optional<multibuf::MultiBuf> value_buf =
      multibuf_allocator().AllocateContiguous(2);
  ASSERT_TRUE(value_buf.has_value());
  ASSERT_EQ(value_buf->CopyFrom(payload).status(), pw::OkStatus());

  StatusWithMultiBuf send_result =
      server->SendNotification(kAttributeHandle2, std::move(*value_buf));
  EXPECT_FALSE(send_result.status.ok());
  EXPECT_TRUE(send_result.buf.has_value());
  server->Close();
}

TEST_F(GattTest, ServerSendNotificationForCharacteristicOwnedByOtherServer) {
  FakeServerDelegate delegate;

  std::array<CharacteristicInfo, 1> characteristic_info_0 = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server_0 =
      gatt().CreateServer(kConnectionHandle1, characteristic_info_0, delegate);
  PW_TEST_ASSERT_OK(server_0);

  std::array<CharacteristicInfo, 1> characteristic_info_1 = {
      CharacteristicInfo{kAttributeHandle2}};
  Result<Server> server_1 =
      gatt().CreateServer(kConnectionHandle1, characteristic_info_1, delegate);
  PW_TEST_ASSERT_OK(server_1);

  std::array<std::byte, 2> payload = {std::byte{0x09}, std::byte{0x0a}};
  std::optional<multibuf::MultiBuf> value_buf =
      multibuf_allocator().AllocateContiguous(2);
  ASSERT_TRUE(value_buf.has_value());
  ASSERT_EQ(value_buf->CopyFrom(payload).status(), pw::OkStatus());

  StatusWithMultiBuf send_result =
      server_0->SendNotification(kAttributeHandle2, std::move(*value_buf));
  EXPECT_FALSE(send_result.status.ok());
  EXPECT_TRUE(send_result.buf.has_value());
  server_0->Close();
}

TEST_F(GattTest, CreateClientAndServerForSameConnection) {
  FakeClientDelegate client_delegate;
  Result<Client> client =
      gatt().CreateClient(kConnectionHandle1, client_delegate);
  PW_TEST_ASSERT_OK(client);

  FakeServerDelegate server_delegate;
  std::array<CharacteristicInfo, 1> characteristic_info = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server = gatt().CreateServer(
      kConnectionHandle1, characteristic_info, server_delegate);
  PW_TEST_ASSERT_OK(server);

  client->Close();
  server->Close();
}

TEST_F(GattTest, ServerSendNotificationInsideHandleWriteAvailable) {
  struct {
    GattTest* test;
    Result<Server> server;
    int write_available_count = 0;
  } capture;
  capture.test = this;

  auto write_available_cb = [&capture](ConnectionHandle handle) {
    ++capture.write_available_count;
    EXPECT_EQ(handle, kConnectionHandle1);

    std::array<std::byte, 2> payload = {std::byte{0x09}, std::byte{0x0a}};
    std::optional<multibuf::MultiBuf> value_buf =
        capture.test->multibuf_allocator().AllocateContiguous(2);
    ASSERT_TRUE(value_buf.has_value());
    ASSERT_EQ(value_buf->CopyFrom(payload).status(), pw::OkStatus());

    StatusWithMultiBuf result = capture.server.value().SendNotification(
        kAttributeHandle1, std::move(*value_buf));
    PW_TEST_ASSERT_OK(result.status);
  };

  FakeServerDelegate delegate(std::move(write_available_cb));
  std::array<CharacteristicInfo, 1> characteristic_info = {
      CharacteristicInfo{kAttributeHandle1}};
  capture.server =
      gatt().CreateServer(kConnectionHandle1, characteristic_info, delegate);
  PW_TEST_ASSERT_OK(capture.server);

  SendEvent(L2capChannelEvent::kWriteAvailable);
  EXPECT_EQ(capture.write_available_count, 1);
  ASSERT_EQ(write_buffers().size(), 1u);
  capture.server->Close();
}

TEST_F(GattTest, ServerWriteAvailableFor2Servers) {
  struct {
    int write_available_count = 0;
  } capture_0;

  auto write_available_cb_0 = [&capture_0](ConnectionHandle handle) {
    ++capture_0.write_available_count;
    EXPECT_EQ(handle, kConnectionHandle1);
  };

  FakeServerDelegate delegate_0(std::move(write_available_cb_0));
  std::array<CharacteristicInfo, 1> characteristic_info_0 = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server_0 = gatt().CreateServer(
      kConnectionHandle1, characteristic_info_0, delegate_0);
  PW_TEST_ASSERT_OK(server_0);

  struct {
    int write_available_count = 0;
  } capture_1;

  auto write_available_cb_1 = [&capture_1](ConnectionHandle handle) {
    ++capture_1.write_available_count;
    EXPECT_EQ(handle, kConnectionHandle1);
  };

  FakeServerDelegate delegate_1(std::move(write_available_cb_1));
  std::array<CharacteristicInfo, 1> characteristic_info_1 = {
      CharacteristicInfo{kAttributeHandle2}};
  Result<Server> server_1 = gatt().CreateServer(
      kConnectionHandle1, characteristic_info_1, delegate_1);
  PW_TEST_ASSERT_OK(server_1);

  SendEvent(L2capChannelEvent::kWriteAvailable);
  EXPECT_EQ(capture_0.write_available_count, 1);
  EXPECT_EQ(capture_1.write_available_count, 1);
  server_1->Close();
}

TEST_F(GattTest, ServerSendNotificationWriteFails) {
  set_simulate_channel_write_failures(true);

  FakeServerDelegate delegate;
  std::array<CharacteristicInfo, 1> characteristic_info = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, characteristic_info, delegate);
  PW_TEST_ASSERT_OK(server);

  std::array<std::byte, 2> payload = {std::byte{0x09}, std::byte{0x0a}};
  std::optional<multibuf::MultiBuf> value_buf =
      multibuf_allocator().AllocateContiguous(2);
  ASSERT_TRUE(value_buf.has_value());
  ASSERT_EQ(value_buf->CopyFrom(payload).status(), pw::OkStatus());

  StatusWithMultiBuf result =
      server->SendNotification(kAttributeHandle1, std::move(*value_buf));
  EXPECT_EQ(result.status, Status::Unavailable());
  EXPECT_TRUE(result.buf.has_value());
  server->Close();
}

TEST_F(GattTest, ServerReceivesWriteWithoutResponse) {
  FakeServerDelegate delegate;
  std::array<CharacteristicInfo, 1> characteristic_info = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, characteristic_info, delegate);
  PW_TEST_ASSERT_OK(server);

  const std::array<uint8_t, 2> kExpectedValue = {0x09, 0x0a};
  std::array<std::byte, 5> att_packet = {
      std::byte{0x52},  // opcode (ATT_WRITE_CMD)
      std::byte{0x01},
      std::byte{0x00},  // handle
      std::byte{0x09},
      std::byte{0x0a}  // value
  };
  ReceiveFromController(att_packet);
  ASSERT_EQ(delegate.write_without_responses().size(), 1u);
  EXPECT_EQ(delegate.write_without_responses()[0].connection_handle,
            kConnectionHandle1);
  EXPECT_EQ(delegate.write_without_responses()[0].value_handle,
            kAttributeHandle1);
  auto contiguous =
      delegate.write_without_responses()[0].value.ContiguousSpan();
  span<const uint8_t> value_span = span_cast<const uint8_t>(*contiguous);
  EXPECT_TRUE(std::equal(value_span.begin(),
                         value_span.end(),
                         kExpectedValue.begin(),
                         kExpectedValue.end()));
  server->Close();
}

TEST_F(GattTest, ServerReceivesInvalidWriteWithoutResponse) {
  FakeServerDelegate delegate;
  std::array<CharacteristicInfo, 1> characteristic_info = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, characteristic_info, delegate);
  PW_TEST_ASSERT_OK(server);
  std::array<std::byte, 2> att_packet = {
      std::byte{0x52},  // opcode (ATT_WRITE_CMD)
      std::byte{0x01},  // first half of handle
  };
  EXPECT_FALSE(ReceiveFromController(att_packet));
  ASSERT_EQ(delegate.write_without_responses().size(), 0u);
  server->Close();
}

TEST_F(GattTest, ServerReceivesWriteWithoutResponseForUnknownHandle) {
  FakeServerDelegate delegate;
  std::array<CharacteristicInfo, 1> characteristic_info = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, characteristic_info, delegate);
  PW_TEST_ASSERT_OK(server);
  std::array<std::byte, 5> att_packet = {
      std::byte{0x52},  // opcode (ATT_WRITE_CMD)
      std::byte{0x09},
      std::byte{0x00},  // handle (9 is not offloaded)
      std::byte{0x09},
      std::byte{0x0a}  // value
  };
  EXPECT_FALSE(ReceiveFromController(att_packet));
  ASSERT_EQ(delegate.write_without_responses().size(), 0u);
  server->Close();
}

TEST_F(GattTest, ServerReceivesWriteWithoutResponseWhileAllocatorExhausted) {
  std::optional<multibuf::MultiBuf> buffer =
      multibuf_allocator().AllocateContiguous(kMultiBufAllocatorCapacity);
  ASSERT_TRUE(buffer.has_value());

  FakeServerDelegate delegate;
  std::array<CharacteristicInfo, 1> characteristic_info = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, characteristic_info, delegate);
  PW_TEST_ASSERT_OK(server);
  std::array<std::byte, 5> att_packet = {
      std::byte{0x52},  // opcode (ATT_WRITE_CMD)
      std::byte{0x01},
      std::byte{0x00},  // handle
      std::byte{0x09},
      std::byte{0x0a}  // value
  };
  EXPECT_TRUE(ReceiveFromController(att_packet));
  ASSERT_EQ(delegate.write_without_responses().size(), 0u);
  server->Close();
}

TEST_F(GattTest, ServerAddCharacteristic) {
  FakeServerDelegate delegate;
  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, /*characteristics=*/{}, delegate);
  PW_TEST_ASSERT_OK(server);
  PW_TEST_ASSERT_OK(
      server->AddCharacteristic(CharacteristicInfo{kAttributeHandle1}));
  std::array<std::byte, 5> att_packet = {
      std::byte{0x52},  // opcode (ATT_WRITE_CMD)
      std::byte{0x01},
      std::byte{0x00},  // handle
      std::byte{0x09},
      std::byte{0x0a}  // value
  };
  ReceiveFromController(att_packet);
  ASSERT_EQ(delegate.write_without_responses().size(), 1u);
  server->Close();
}

TEST_F(GattTest, ServerAddCharacteristicAlreadyExists) {
  FakeServerDelegate delegate;
  std::array<CharacteristicInfo, 1> characteristic_info = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, characteristic_info, delegate);
  PW_TEST_ASSERT_OK(server);
  EXPECT_EQ(server->AddCharacteristic(characteristic_info[0]),
            Status::AlreadyExists());
  server->Close();
}

TEST_F(GattTest, ServerAddCharacteristicConnectionNotFound) {
  FakeServerDelegate delegate;
  std::array<CharacteristicInfo, 1> characteristic_info = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, characteristic_info, delegate);
  PW_TEST_ASSERT_OK(server);
  SendEvent(L2capChannelEvent::kChannelClosedByOther);
  EXPECT_EQ(server->AddCharacteristic(characteristic_info[0]),
            Status::FailedPrecondition());
  server->Close();
}

TEST_F(GattTest, ServerAddCharacteristicAllocationFailure) {
  FakeServerDelegate delegate;
  Result<Server> server = gatt().CreateServer(kConnectionHandle1, {}, delegate);
  PW_TEST_ASSERT_OK(server);
  allocator().Exhaust();
  EXPECT_EQ(server->AddCharacteristic(CharacteristicInfo{kAttributeHandle1}),
            Status::ResourceExhausted());
  server->Close();
}

TEST_F(GattTest, ServerRemoveCharacteristic) {
  FakeServerDelegate delegate;
  std::array<CharacteristicInfo, 1> characteristic_info = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, characteristic_info, delegate);
  PW_TEST_ASSERT_OK(server);
  PW_TEST_ASSERT_OK(server->RemoveCharacteristic(characteristic_info[0]));
  // Write commands for the removed characteristic should be ignored and
  // forwarded.
  std::array<std::byte, 5> att_packet = {
      std::byte{0x52},  // opcode (ATT_WRITE_CMD)
      std::byte{0x01},
      std::byte{0x00},  // handle
      std::byte{0x09},
      std::byte{0x0a}  // value
  };
  EXPECT_FALSE(ReceiveFromController(att_packet));
  ASSERT_EQ(delegate.write_without_responses().size(), 0u);
  server->Close();
}

TEST_F(GattTest, ServerRemoveCharacteristicConnectionClosed) {
  FakeServerDelegate delegate;
  std::array<CharacteristicInfo, 1> characteristic_info = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, characteristic_info, delegate);
  PW_TEST_ASSERT_OK(server);
  SendEvent(L2capChannelEvent::kChannelClosedByOther);
  EXPECT_EQ(server->RemoveCharacteristic(characteristic_info[0]),
            Status::FailedPrecondition());
  server->Close();
}

TEST_F(GattTest, ServerRemoveCharacteristicThatIsNotOffloaded) {
  FakeServerDelegate delegate;
  std::array<CharacteristicInfo, 1> characteristic_info = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, characteristic_info, delegate);
  PW_TEST_ASSERT_OK(server);
  EXPECT_EQ(server->RemoveCharacteristic(CharacteristicInfo{kAttributeHandle2}),
            Status::NotFound());
  server->Close();
}

TEST_F(GattTest, ServerRemoveCharacteristicOffloadedByDifferentServer) {
  FakeServerDelegate delegate;

  std::array<CharacteristicInfo, 1> characteristic_info_0 = {
      CharacteristicInfo{kAttributeHandle1}};
  Result<Server> server_0 =
      gatt().CreateServer(kConnectionHandle1, characteristic_info_0, delegate);
  PW_TEST_ASSERT_OK(server_0);

  std::array<CharacteristicInfo, 1> characteristic_info_1 = {
      CharacteristicInfo{kAttributeHandle2}};
  Result<Server> server_1 =
      gatt().CreateServer(kConnectionHandle1, characteristic_info_1, delegate);
  PW_TEST_ASSERT_OK(server_1);

  EXPECT_EQ(
      server_1->RemoveCharacteristic(CharacteristicInfo{kAttributeHandle1}),
      Status::NotFound());
  server_1->Close();
}

TEST_F(GattTest, CreateClientFailsIfConnectionClosedDuringIntercept) {
  FakeClientDelegate delegate;
  bool hook_fired = false;
  set_intercept_channel_hook(
      [&hook_fired](ConnectionHandle, ChannelEventCallback& event_fn) {
        if (!hook_fired) {
          hook_fired = true;
          event_fn(L2capChannelEvent::kChannelClosedByOther);
        }
        return OkStatus();
      });

  Result<Client> client = gatt().CreateClient(kConnectionHandle1, delegate);
  EXPECT_EQ(client.status(), Status::Unavailable());
  EXPECT_TRUE(hook_fired);

  // Subsequent creation on the same connection handle should succeed.
  Result<Client> retry_client =
      gatt().CreateClient(kConnectionHandle1, delegate);
  PW_TEST_ASSERT_OK(retry_client);
  retry_client->Close();
}

TEST_F(GattTest, ConcurrentCreateClientOnSameConnectionReturnsUnavailable) {
  FakeClientDelegate delegate1;
  FakeClientDelegate delegate2;
  bool nested_attempted = false;
  Status nested_status = OkStatus();

  struct {
    GattTest& test;
    FakeClientDelegate& delegate2;
    bool& nested_attempted;
    Status& nested_status;
  } hook_ctx{*this, delegate2, nested_attempted, nested_status};

  set_intercept_channel_hook(
      [&hook_ctx](ConnectionHandle handle, ChannelEventCallback&) {
        if (handle == kConnectionHandle1 && !hook_ctx.nested_attempted) {
          hook_ctx.nested_attempted = true;
          // Another caller attempting to create a client on the same connection
          // while interception is still in progress should fail fast with
          // Unavailable instead of deadlocking.
          Result<Client> nested_client = hook_ctx.test.gatt().CreateClient(
              kConnectionHandle1, hook_ctx.delegate2);
          hook_ctx.nested_status = nested_client.status();
        }
        return OkStatus();
      });

  Result<Client> client1 = gatt().CreateClient(kConnectionHandle1, delegate1);
  PW_TEST_ASSERT_OK(client1);
  EXPECT_TRUE(nested_attempted);
  EXPECT_EQ(nested_status, Status::Unavailable());

  // Once the ATT channel is intercepted, creating a second client on the same
  // connection succeeds.
  Result<Client> client2 = gatt().CreateClient(kConnectionHandle1, delegate2);
  PW_TEST_ASSERT_OK(client2);
  client2->Close();
  client1->Close();
}

TEST_F(GattTest, CreateClientOnDifferentConnectionDuringInterceptSucceeds) {
  FakeClientDelegate delegate1;
  FakeClientDelegate delegate2;
  std::optional<Client> client2;
  bool nested_attempted = false;

  struct {
    GattTest& test;
    FakeClientDelegate& delegate2;
    std::optional<Client>& client2;
    bool& nested_attempted;
  } hook_ctx{*this, delegate2, client2, nested_attempted};

  set_intercept_channel_hook(
      [&hook_ctx](ConnectionHandle handle, ChannelEventCallback&) {
        if (handle == kConnectionHandle1 && !hook_ctx.nested_attempted) {
          hook_ctx.nested_attempted = true;
          // Creating a client on a different connection (e.g. from another
          // thread or an L2CAP callback) must not deadlock or fail while
          // kConnectionHandle1 is being intercepted.
          Result<Client> result = hook_ctx.test.gatt().CreateClient(
              kConnectionHandle2, hook_ctx.delegate2);
          PW_TEST_EXPECT_OK(result);
          if (result.ok()) {
            hook_ctx.client2.emplace(std::move(*result));
          }
        }
        return OkStatus();
      });

  Result<Client> client1 = gatt().CreateClient(kConnectionHandle1, delegate1);
  PW_TEST_ASSERT_OK(client1);
  EXPECT_TRUE(nested_attempted);
  ASSERT_TRUE(client2.has_value());

  client2->Close();
  client1->Close();
}

TEST_F(GattTest,
       StaleClientInterceptNotificationReturnsNotFoundDuringAndAfterReopen) {
  FakeClientDelegate delegate1;
  Result<Client> stale_client =
      gatt().CreateClient(kConnectionHandle1, delegate1);
  PW_TEST_ASSERT_OK(stale_client);

  // Close the connection so stale_client is no longer registered.
  SendEvent(L2capChannelEvent::kChannelClosedByOther);
  ASSERT_EQ(delegate1.errors().size(), 1u);

  // While the same connection handle is being re-intercepted (placeholder
  // Connection with att_channel == nullptr), calling InterceptNotification()
  // on the stale client must return NotFound.
  bool hook_fired = false;
  Status status_during_intercept = OkStatus();
  struct {
    Result<Client>& stale_client;
    bool& hook_fired;
    Status& status_during_intercept;
  } hook_ctx{stale_client, hook_fired, status_during_intercept};
  set_intercept_channel_hook(
      [&hook_ctx](ConnectionHandle handle, ChannelEventCallback&) {
        if (handle == kConnectionHandle1 && !hook_ctx.hook_fired) {
          hook_ctx.hook_fired = true;
          hook_ctx.status_during_intercept =
              hook_ctx.stale_client->InterceptNotification(kAttributeHandle1);
        }
        return OkStatus();
      });

  FakeClientDelegate delegate2;
  Result<Client> new_client =
      gatt().CreateClient(kConnectionHandle1, delegate2);
  PW_TEST_ASSERT_OK(new_client);
  EXPECT_TRUE(hook_fired);
  EXPECT_EQ(status_during_intercept, Status::NotFound());

  // Once the connection is re-opened, the stale client is still not registered
  // in Connection::clients, so InterceptNotification() must return NotFound.
  EXPECT_EQ(stale_client->InterceptNotification(kAttributeHandle1),
            Status::NotFound());

  // Delivering a notification for kAttributeHandle1 must not crash looking up
  // stale_client and must not be delivered to either delegate.
  std::array<std::byte, 4> att_packet = {
      std::byte{0x1b},  // opcode: ATT_HANDLE_VALUE_NTF
      std::byte{0x01},  // attribute_handle low
      std::byte{0x00},  // attribute_handle high
      std::byte{0x42},  // attribute value (1 byte)
  };
  ASSERT_EQ(receive_from_controller_functions().size(), 2u);
  EXPECT_FALSE(receive_from_controller_functions()[1](
      att_packet, kConnectionHandle1, kAttFixedChannelId, kAttFixedChannelId));
  EXPECT_EQ(delegate1.notifications().size(), 0u);
  EXPECT_EQ(delegate2.notifications().size(), 0u);

  new_client->Close();
  stale_client->Close();
}

TEST_F(GattTest, CreateServerDuplicateCharacteristicReturnsAlreadyExists) {
  FakeServerDelegate delegate1;
  FakeServerDelegate delegate2;
  std::array<CharacteristicInfo, 1> characteristics = {
      CharacteristicInfo{kAttributeHandle1},
  };

  Result<Server> server1 =
      gatt().CreateServer(kConnectionHandle1, characteristics, delegate1);
  PW_TEST_ASSERT_OK(server1);

  Result<Server> server2 =
      gatt().CreateServer(kConnectionHandle1, characteristics, delegate2);
  EXPECT_EQ(server2.status(), Status::AlreadyExists());
  server1->Close();
}

TEST_F(GattTest, CreateServerFailsIfConnectionClosedDuringIntercept) {
  FakeServerDelegate delegate;
  std::array<CharacteristicInfo, 1> characteristics = {
      CharacteristicInfo{kAttributeHandle1},
  };
  bool hook_fired = false;
  set_intercept_channel_hook(
      [&hook_fired](ConnectionHandle, ChannelEventCallback& event_fn) {
        if (!hook_fired) {
          hook_fired = true;
          event_fn(L2capChannelEvent::kChannelClosedByOther);
        }
        return OkStatus();
      });

  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, characteristics, delegate);
  EXPECT_EQ(server.status(), Status::Unavailable());
  EXPECT_TRUE(hook_fired);

  // Subsequent creation on the same connection handle should succeed.
  Result<Server> retry_server =
      gatt().CreateServer(kConnectionHandle1, characteristics, delegate);
  PW_TEST_ASSERT_OK(retry_server);
  retry_server->Close();
}

TEST_F(GattTest, ConcurrentCreateServerOnSameConnectionReturnsUnavailable) {
  FakeServerDelegate delegate1;
  FakeServerDelegate delegate2;
  std::array<CharacteristicInfo, 1> characteristics1 = {
      CharacteristicInfo{kAttributeHandle1},
  };
  std::array<CharacteristicInfo, 1> characteristics2 = {
      CharacteristicInfo{kAttributeHandle2},
  };
  bool nested_attempted = false;
  Status nested_status = OkStatus();

  struct {
    GattTest& test;
    span<const CharacteristicInfo> characteristics2;
    FakeServerDelegate& delegate2;
    bool& nested_attempted;
    Status& nested_status;
  } hook_ctx{
      *this, characteristics2, delegate2, nested_attempted, nested_status};

  set_intercept_channel_hook([&hook_ctx](ConnectionHandle handle,
                                         ChannelEventCallback&) {
    if (handle == kConnectionHandle1 && !hook_ctx.nested_attempted) {
      hook_ctx.nested_attempted = true;
      Result<Server> nested_server = hook_ctx.test.gatt().CreateServer(
          kConnectionHandle1, hook_ctx.characteristics2, hook_ctx.delegate2);
      hook_ctx.nested_status = nested_server.status();
    }
    return OkStatus();
  });

  Result<Server> server1 =
      gatt().CreateServer(kConnectionHandle1, characteristics1, delegate1);
  PW_TEST_ASSERT_OK(server1);
  EXPECT_TRUE(nested_attempted);
  EXPECT_EQ(nested_status, Status::Unavailable());

  // Once the ATT channel is intercepted, creating a second server on the same
  // connection succeeds.
  Result<Server> server2 =
      gatt().CreateServer(kConnectionHandle1, characteristics2, delegate2);
  PW_TEST_ASSERT_OK(server2);
  server2->Close();
  server1->Close();
}

TEST_F(GattTest, CreateServerOnDifferentConnectionDuringInterceptSucceeds) {
  FakeServerDelegate delegate1;
  FakeServerDelegate delegate2;
  std::array<CharacteristicInfo, 1> characteristics = {
      CharacteristicInfo{kAttributeHandle1},
  };
  std::optional<Server> server2;
  bool nested_attempted = false;

  struct {
    GattTest& test;
    span<const CharacteristicInfo> characteristics;
    FakeServerDelegate& delegate2;
    std::optional<Server>& server2;
    bool& nested_attempted;
  } hook_ctx{*this, characteristics, delegate2, server2, nested_attempted};

  set_intercept_channel_hook(
      [&hook_ctx](ConnectionHandle handle, ChannelEventCallback&) {
        if (handle == kConnectionHandle1 && !hook_ctx.nested_attempted) {
          hook_ctx.nested_attempted = true;
          Result<Server> result = hook_ctx.test.gatt().CreateServer(
              kConnectionHandle2, hook_ctx.characteristics, hook_ctx.delegate2);
          PW_TEST_EXPECT_OK(result);
          if (result.ok()) {
            hook_ctx.server2.emplace(std::move(*result));
          }
        }
        return OkStatus();
      });

  Result<Server> server1 =
      gatt().CreateServer(kConnectionHandle1, characteristics, delegate1);
  PW_TEST_ASSERT_OK(server1);
  EXPECT_TRUE(nested_attempted);
  ASSERT_TRUE(server2.has_value());

  server2->Close();
  server1->Close();
}

#if PW_THREAD_JOINING_ENABLED

class ReentrantClientDelegate final : public Client::Delegate {
 public:
  void set_client(Client* client) { client_ = client; }

  std::atomic<bool> entered_callback{false};
  std::atomic<bool> exited_callback{false};

 private:
  void DoHandleNotification(ConnectionHandle,
                            AttributeHandle value_handle,
                            multibuf::MultiBuf&&) override {
    entered_callback = true;
    // Re-entrant call into Gatt: Gatt::CancelInterceptNotification takes
    // std::lock_guard lock(mutex_) on the same non-recursive pw::sync::Mutex
    // used by the RX path. This should not deadlock because the RX path invokes
    // this callback outside of the lock.
    PW_TEST_EXPECT_OK(client_->CancelInterceptNotification(value_handle));
    exited_callback = true;
  }

  void DoHandleError(Error, ConnectionHandle) override {}

  Client* client_ = nullptr;
};

class ReentrantServerDelegate final : public Server::Delegate {
 public:
  void set_server(Server* server) { server_ = server; }

  std::atomic<bool> entered_callback{false};
  std::atomic<bool> exited_callback{false};

 private:
  void DoHandleWriteWithoutResponse(ConnectionHandle,
                                    AttributeHandle value_handle,
                                    multibuf::MultiBuf&&) override {
    entered_callback = true;
    // Re-entrant call into Gatt: Server::RemoveCharacteristic takes
    // std::lock_guard lock(mutex_) on the same non-recursive pw::sync::Mutex
    // used by the RX path. This should not deadlock because the RX path invokes
    // this callback outside of the lock.
    PW_TEST_EXPECT_OK(
        server_->RemoveCharacteristic(CharacteristicInfo{value_handle}));
    exited_callback = true;
  }

  void DoHandleWriteAvailable(ConnectionHandle) override {}
  void DoHandleError(Error, ConnectionHandle) override {}

  Server* server_ = nullptr;
};

// Verify that calling Client::Delegate::DoHandleNotification does not deadlock
// if the delegate calls back into Client/Gatt APIs (reentrancy).
// This test simulates the controller->host RX path on a separate thread and
// uses a watchdog to detect if it gets stuck holding the Gatt mutex.
TEST_F(GattTest, DoHandleNotificationReentrancyDoesNotDeadlock) {
  ReentrantClientDelegate delegate;

  Result<Client> client = gatt().CreateClient(kConnectionHandle1, delegate);
  PW_TEST_ASSERT_OK(client);
  delegate.set_client(&client.value());
  PW_TEST_ASSERT_OK(client->InterceptNotification(kAttributeHandle1));

  std::array<std::byte, 4> att_packet = {
      std::byte{0x1b},  // opcode: ATT_HANDLE_VALUE_NTF
      std::byte{0x01},  // attribute_handle low
      std::byte{0x00},  // attribute_handle high
      std::byte{0x42},  // attribute value (1 byte)
  };

  // Deliver on a separate thread to model the controller->host RX path.
  pw::sync::TimedThreadNotification rx_done;
  pw::thread::test::TestThreadContext thread_context;
  struct {
    GattTest& test;
    span<std::byte> packet;
    pw::sync::TimedThreadNotification& notification;
  } rx_ctx{*this, att_packet, rx_done};
  pw::Thread rx_thread(thread_context.options(), [&rx_ctx] {
    rx_ctx.test.ReceiveFromController(rx_ctx.packet);
    rx_ctx.notification.release();
  });

  // Watchdog: If RX thread doesn't finish in 300s, it likely deadlocked.
  using namespace std::chrono_literals;
  if (!rx_done.try_acquire_for(300s)) {
    EXPECT_TRUE(delegate.entered_callback.load())
        << "expected RX thread to reach DoHandleNotification";
    EXPECT_FALSE(delegate.exited_callback.load());
    ADD_FAILURE() << "Self-deadlock on Gatt::mutex_ in DoHandleNotification "
                     "re-entrant path";
    rx_thread.detach();
    return;
  }

  rx_thread.join();
  EXPECT_TRUE(delegate.entered_callback.load());
  EXPECT_TRUE(delegate.exited_callback.load());
}

// Verify that calling Server::Delegate::DoHandleWriteWithoutResponse does not
// deadlock if the delegate calls back into Server/Gatt APIs (reentrancy).
TEST_F(GattTest, DoHandleWriteWithoutResponseReentrancyDoesNotDeadlock) {
  ReentrantServerDelegate delegate;

  CharacteristicInfo characteristics[] = {
      CharacteristicInfo{kAttributeHandle1},
  };
  Result<Server> server =
      gatt().CreateServer(kConnectionHandle1, characteristics, delegate);
  PW_TEST_ASSERT_OK(server);
  delegate.set_server(&server.value());

  std::array<std::byte, 4> att_packet = {
      std::byte{0x52},  // opcode: ATT_WRITE_CMD
      std::byte{0x01},  // attribute_handle low
      std::byte{0x00},  // attribute_handle high
      std::byte{0x42},  // attribute value (1 byte)
  };

  pw::sync::TimedThreadNotification rx_done;
  pw::thread::test::TestThreadContext thread_context;
  struct {
    GattTest& test;
    span<std::byte> packet;
    pw::sync::TimedThreadNotification& notification;
  } rx_ctx{*this, att_packet, rx_done};
  pw::Thread rx_thread(thread_context.options(), [&rx_ctx] {
    rx_ctx.test.ReceiveFromController(rx_ctx.packet);
    rx_ctx.notification.release();
  });

  // Watchdog: If RX thread doesn't finish in 300s, it likely deadlocked.
  using namespace std::chrono_literals;
  if (!rx_done.try_acquire_for(300s)) {
    EXPECT_TRUE(delegate.entered_callback.load())
        << "expected RX thread to reach DoHandleWriteWithoutResponse";
    EXPECT_FALSE(delegate.exited_callback.load());
    ADD_FAILURE()
        << "Self-deadlock on Gatt::mutex_ in DoHandleWriteWithoutResponse "
           "re-entrant path";
    rx_thread.detach();
    return;
  }

  rx_thread.join();
  EXPECT_TRUE(delegate.entered_callback.load());
  EXPECT_TRUE(delegate.exited_callback.load());
}

// Verify that CreateClient() does not hold Gatt::mutex_ across
// L2capChannelManagerInterface::InterceptBasicModeChannel(). In async
// ProxyHost mode, InterceptBasicModeChannel() blocks on the dispatcher thread,
// which concurrently invokes controller RX callbacks that acquire Gatt::mutex_.
TEST_F(GattTest, CreateClientDoesNotDeadlockWithConcurrentControllerRx) {
  FakeClientDelegate delegate1;
  Result<Client> client1 = gatt().CreateClient(kConnectionHandle1, delegate1);
  PW_TEST_ASSERT_OK(client1);
  PW_TEST_ASSERT_OK(client1->InterceptNotification(kAttributeHandle1));

  std::array<std::byte, 4> att_packet = {
      std::byte{0x1b},  // opcode: ATT_HANDLE_VALUE_NTF
      std::byte{0x01},  // attribute_handle low
      std::byte{0x00},  // attribute_handle high
      std::byte{0x42},  // attribute value (1 byte)
  };

  pw::sync::ThreadNotification in_intercept;
  pw::sync::ThreadNotification rx_done;
  struct {
    GattTest& test;
    span<std::byte> packet;
    pw::sync::ThreadNotification& in_intercept;
    pw::sync::ThreadNotification& rx_done;
  } ctx{*this, att_packet, in_intercept, rx_done};

  set_intercept_channel_hook(
      [&ctx](ConnectionHandle handle, ChannelEventCallback&) {
        if (handle != kConnectionHandle2) {
          return OkStatus();
        }
        // Signal the RX thread to deliver a notification while this thread is
        // inside InterceptBasicModeChannel(), simulating async ProxyHost
        // waiting on the dispatcher thread.
        ctx.in_intercept.release();
        ctx.rx_done.acquire();
        return OkStatus();
      });

  pw::thread::test::TestThreadContext thread_context;
  pw::Thread rx_thread(thread_context.options(), [&ctx] {
    ctx.in_intercept.acquire();
    EXPECT_TRUE(ctx.test.ReceiveFromController(ctx.packet));
    ctx.rx_done.release();
  });

  FakeClientDelegate delegate2;
  Result<Client> client2 = gatt().CreateClient(kConnectionHandle2, delegate2);
  rx_thread.join();

  PW_TEST_ASSERT_OK(client2);
  EXPECT_EQ(delegate1.notifications().size(), 1u);
  client2->Close();
  client1->Close();
}

// Verify that CreateServer() does not hold Gatt::mutex_ across
// L2capChannelManagerInterface::InterceptBasicModeChannel().
TEST_F(GattTest, CreateServerDoesNotDeadlockWithConcurrentControllerRx) {
  FakeServerDelegate delegate1;
  std::array<CharacteristicInfo, 1> characteristics = {
      CharacteristicInfo{kAttributeHandle1},
  };
  Result<Server> server1 =
      gatt().CreateServer(kConnectionHandle1, characteristics, delegate1);
  PW_TEST_ASSERT_OK(server1);

  std::array<std::byte, 4> att_packet = {
      std::byte{0x52},  // opcode: ATT_WRITE_CMD
      std::byte{0x01},  // attribute_handle low
      std::byte{0x00},  // attribute_handle high
      std::byte{0x42},  // attribute value (1 byte)
  };

  pw::sync::ThreadNotification in_intercept;
  pw::sync::ThreadNotification rx_done;
  struct {
    GattTest& test;
    span<std::byte> packet;
    pw::sync::ThreadNotification& in_intercept;
    pw::sync::ThreadNotification& rx_done;
  } ctx{*this, att_packet, in_intercept, rx_done};

  set_intercept_channel_hook(
      [&ctx](ConnectionHandle handle, ChannelEventCallback&) {
        if (handle != kConnectionHandle2) {
          return OkStatus();
        }
        ctx.in_intercept.release();
        ctx.rx_done.acquire();
        return OkStatus();
      });

  pw::thread::test::TestThreadContext thread_context;
  pw::Thread rx_thread(thread_context.options(), [&ctx] {
    ctx.in_intercept.acquire();
    EXPECT_TRUE(ctx.test.ReceiveFromController(ctx.packet));
    ctx.rx_done.release();
  });

  FakeServerDelegate delegate2;
  Result<Server> server2 =
      gatt().CreateServer(kConnectionHandle2, characteristics, delegate2);
  rx_thread.join();

  PW_TEST_ASSERT_OK(server2);
  EXPECT_EQ(delegate1.write_without_responses().size(), 1u);
  server2->Close();
  server1->Close();
}

// Verify ABA safety when placeholder #1 is closed and a second interception
// inserts placeholder #2 for the same handle before intercept #1 fails.
TEST_F(GattTest, InterceptFailureDoesNotEraseNewerPlaceholder) {
  pw::sync::ThreadNotification start_second_intercept;
  pw::sync::ThreadNotification second_placeholder_inserted;
  pw::sync::ThreadNotification allow_second_intercept_to_finish;
  std::atomic<int> intercept_call_count{0};

  struct {
    pw::sync::ThreadNotification& start_second_intercept;
    pw::sync::ThreadNotification& second_placeholder_inserted;
    pw::sync::ThreadNotification& allow_second_intercept_to_finish;
    std::atomic<int>& intercept_call_count;
  } hook_ctx{start_second_intercept,
             second_placeholder_inserted,
             allow_second_intercept_to_finish,
             intercept_call_count};

  set_intercept_channel_hook([&hook_ctx](ConnectionHandle handle,
                                         ChannelEventCallback& event_fn) {
    EXPECT_EQ(handle, kConnectionHandle1);
    const int call_index =
        hook_ctx.intercept_call_count.fetch_add(1, std::memory_order_relaxed);
    if (call_index == 0) {
      // Close placeholder #1 while intercept #1 is in flight, then let
      // thread 2 insert placeholder #2 before intercept #1 fails.
      event_fn(L2capChannelEvent::kChannelClosedByOther);
      hook_ctx.start_second_intercept.release();
      hook_ctx.second_placeholder_inserted.acquire();
      return Status::Unavailable();
    }
    hook_ctx.second_placeholder_inserted.release();
    hook_ctx.allow_second_intercept_to_finish.acquire();
    return OkStatus();
  });

  FakeClientDelegate delegate2;
  Result<Client> client2 = Status::Unknown();
  pw::thread::test::TestThreadContext thread_context;
  struct {
    GattTest& test;
    pw::sync::ThreadNotification& start_second_intercept;
    FakeClientDelegate& delegate2;
    Result<Client>& client2;
  } thread_ctx{*this, start_second_intercept, delegate2, client2};
  pw::Thread second_thread(thread_context.options(), [&thread_ctx] {
    thread_ctx.start_second_intercept.acquire();
    thread_ctx.client2 = thread_ctx.test.gatt().CreateClient(
        kConnectionHandle1, thread_ctx.delegate2);
  });

  FakeClientDelegate delegate1;
  Result<Client> client1 = gatt().CreateClient(kConnectionHandle1, delegate1);
  EXPECT_EQ(client1.status(), Status::Unavailable());
  EXPECT_EQ(live_channels(), 0u);

  // Release intercept #2 now that intercept #1 has finished handling its error.
  allow_second_intercept_to_finish.release();
  second_thread.join();

  PW_TEST_ASSERT_OK(client2);
  EXPECT_EQ(live_channels(), 1u);
  PW_TEST_ASSERT_OK(client2->InterceptNotification(kAttributeHandle1));

  std::array<std::byte, 4> att_packet = {
      std::byte{0x1b},  // opcode: ATT_HANDLE_VALUE_NTF
      std::byte{0x01},  // attribute_handle low
      std::byte{0x00},  // attribute_handle high
      std::byte{0x42},  // attribute value (1 byte)
  };
  EXPECT_TRUE(ReceiveFromController(att_packet));
  EXPECT_EQ(delegate2.notifications().size(), 1u);
  client2->Close();
}

// Verify ABA safety when placeholder #1 is closed and a second interception
// inserts placeholder #2 for the same handle before intercept #1 succeeds.
TEST_F(GattTest, StaleInterceptSuccessDoesNotOverwriteNewerPlaceholder) {
  pw::sync::ThreadNotification start_second_intercept;
  pw::sync::ThreadNotification second_placeholder_inserted;
  pw::sync::ThreadNotification allow_second_intercept_to_finish;
  std::atomic<int> intercept_call_count{0};

  struct {
    pw::sync::ThreadNotification& start_second_intercept;
    pw::sync::ThreadNotification& second_placeholder_inserted;
    pw::sync::ThreadNotification& allow_second_intercept_to_finish;
    std::atomic<int>& intercept_call_count;
  } hook_ctx{start_second_intercept,
             second_placeholder_inserted,
             allow_second_intercept_to_finish,
             intercept_call_count};

  set_intercept_channel_hook([&hook_ctx](ConnectionHandle handle,
                                         ChannelEventCallback& event_fn) {
    EXPECT_EQ(handle, kConnectionHandle1);
    const int call_index =
        hook_ctx.intercept_call_count.fetch_add(1, std::memory_order_relaxed);
    if (call_index == 0) {
      // Close placeholder #1 while intercept #1 is in flight, then let
      // thread 2 insert placeholder #2 before intercept #1 returns a stale
      // channel.
      event_fn(L2capChannelEvent::kChannelClosedByOther);
      hook_ctx.start_second_intercept.release();
      hook_ctx.second_placeholder_inserted.acquire();
      return OkStatus();
    }
    hook_ctx.second_placeholder_inserted.release();
    hook_ctx.allow_second_intercept_to_finish.acquire();
    return OkStatus();
  });

  FakeClientDelegate delegate2;
  Result<Client> client2 = Status::Unknown();
  pw::thread::test::TestThreadContext thread_context;
  struct {
    GattTest& test;
    pw::sync::ThreadNotification& start_second_intercept;
    FakeClientDelegate& delegate2;
    Result<Client>& client2;
  } thread_ctx{*this, start_second_intercept, delegate2, client2};
  pw::Thread second_thread(thread_context.options(), [&thread_ctx] {
    thread_ctx.start_second_intercept.acquire();
    thread_ctx.client2 = thread_ctx.test.gatt().CreateClient(
        kConnectionHandle1, thread_ctx.delegate2);
  });

  FakeClientDelegate delegate1;
  Result<Client> client1 = gatt().CreateClient(kConnectionHandle1, delegate1);
  EXPECT_EQ(client1.status(), Status::Unavailable());
  // The stale ChannelProxy from intercept #1 must have been discarded instead
  // of installed into placeholder #2.
  EXPECT_EQ(live_channels(), 0u);

  allow_second_intercept_to_finish.release();
  second_thread.join();

  PW_TEST_ASSERT_OK(client2);
  EXPECT_EQ(live_channels(), 1u);
  PW_TEST_ASSERT_OK(client2->InterceptNotification(kAttributeHandle1));

  std::array<std::byte, 4> att_packet = {
      std::byte{0x1b},  // opcode: ATT_HANDLE_VALUE_NTF
      std::byte{0x01},  // attribute_handle low
      std::byte{0x00},  // attribute_handle high
      std::byte{0x42},  // attribute value (1 byte)
  };
  ASSERT_EQ(receive_from_controller_functions().size(), 2u);
  EXPECT_TRUE(receive_from_controller_functions()[1](
      att_packet, kConnectionHandle1, kAttFixedChannelId, kAttFixedChannelId));
  EXPECT_EQ(delegate2.notifications().size(), 1u);
  client2->Close();
}

#endif  // PW_THREAD_JOINING_ENABLED

}  // namespace
}  // namespace pw::bluetooth::proxy::gatt
