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

#include "pw_bluetooth_sapphire/internal/host/testing/fake_controller.h"

#include <pw_async/fake_dispatcher_fixture.h>
#include <pw_async/task.h>
#include <pw_bluetooth/hci_android.emb.h>
#include <pw_bluetooth/hci_commands.emb.h>
#include <pw_bluetooth/hci_events.emb.h>
#include <pw_function/function.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <vector>

#include "pw_bluetooth/emboss_util.h"
#include "pw_bluetooth_sapphire/internal/host/common/byte_buffer.h"
#include "pw_bluetooth_sapphire/internal/host/common/device_address.h"
#include "pw_bluetooth_sapphire/internal/host/common/device_class.h"
#include "pw_bluetooth_sapphire/internal/host/hci-spec/constants.h"
#include "pw_bluetooth_sapphire/internal/host/hci-spec/defaults.h"
#include "pw_bluetooth_sapphire/internal/host/hci-spec/protocol.h"
#include "pw_bluetooth_sapphire/internal/host/hci-spec/vendor_protocol.h"
#include "pw_bluetooth_sapphire/internal/host/l2cap/a2dp_offload_manager.h"
#include "pw_bluetooth_sapphire/internal/host/testing/fake_peer.h"
#include "pw_bluetooth_sapphire/internal/host/testing/test_packets.h"
#include "pw_unit_test/framework.h"

namespace bt::testing {

namespace android_hci = hci_spec::vendor::android;
namespace android_emb = pw::bluetooth::vendor::android_hci;
namespace pwemb = pw::bluetooth::emboss;

using FakeControllerTest = pw::async::test::FakeDispatcherFixture;

TEST_F(FakeControllerTest, TestInquiryCommand) {
  FakeController controller(dispatcher());

  int event_cb_count = 0;
  controller.SetEventFunction([&event_cb_count](
                                  pw::span<const std::byte> packet_bytes) {
    PW_TEST_ASSERT_OK_AND_ASSIGN(
        auto header_view,
        pw::bluetooth::MakeEmbossView<pw::bluetooth::emboss::EventHeaderView>(
            packet_bytes));

    if (header_view.event_code_uint().Read() ==
        hci_spec::kCommandStatusEventCode) {
      PW_TEST_ASSERT_OK_AND_ASSIGN(
          auto command_status_view,
          pw::bluetooth::MakeEmbossView<
              pw::bluetooth::emboss::CommandStatusEventView>(packet_bytes));
      EXPECT_EQ(command_status_view.status().Read(),
                pw::bluetooth::emboss::StatusCode::SUCCESS);
      ++event_cb_count;
    } else if (header_view.event_code_uint().Read() ==
               hci_spec::kInquiryCompleteEventCode) {
      PW_TEST_ASSERT_OK_AND_ASSIGN(
          auto inquiry_complete_view,
          pw::bluetooth::MakeEmbossView<
              pw::bluetooth::emboss::InquiryCompleteEventView>(packet_bytes));
      EXPECT_EQ(inquiry_complete_view.status().Read(),
                pw::bluetooth::emboss::StatusCode::SUCCESS);
      ++event_cb_count;
    } else {
      ADD_FAILURE() << "Unexpected Event packet received";
    }
  });

  auto inquiry =
      hci::CommandPacket::New<pw::bluetooth::emboss::InquiryCommandWriter>(
          hci_spec::kInquiry);
  auto view = inquiry.view_t();
  view.lap().Write(pw::bluetooth::emboss::InquiryAccessCode::GIAC);
  view.inquiry_length().Write(8);
  view.num_responses().Write(0);
  controller.SendCommand(inquiry.data().subspan());

  // The maximum amount of time before Inquiry is halted is calculated as
  // inquiry_length * 1.28 s. FakeController:OnInquiry simulates this by posting
  // the InquiryCompleteEvent to be returned after this duration.
  RunFor(std::chrono::milliseconds(
      static_cast<int64_t>(view.inquiry_length().Read()) * 1280));

  EXPECT_EQ(event_cb_count, 2);
}

namespace {

template <typename WriterT, size_t Size, typename... ViewArgs>
void BuildAndSendApcfCmd(FakeController& controller,
                         android_emb::ApcfSubOpcode sub_opcode,
                         uint8_t filter_index,
                         ViewArgs... view_args) {
  auto cmd = hci::CommandPacket::New<WriterT>(android_hci::kLEApcf, Size);
  auto view = cmd.template view<WriterT>(view_args...);
  view.vendor_command().sub_opcode().Write(static_cast<uint8_t>(sub_opcode));
  view.action().Write(android_emb::ApcfAction::ADD);
  view.filter_index().Write(filter_index);

  if constexpr (std::is_same_v<WriterT,
                               android_emb::LEApcfAdTypeCommandWriter>) {
    view.ad_type().Write(pw::bluetooth::emboss::CommonDataType::FLAGS);
    view.ad_data_length().Write(0);
  }

  controller.SendCommand(cmd.data().subspan());
}

void SendAddFilterCommand(FakeController& controller,
                          android_emb::ApcfSubOpcode sub_opcode,
                          uint8_t filter_index) {
#define SEND_APCF_ADD_CMD(opcode_name, struct_name, ...)             \
  case android_emb::ApcfSubOpcode::opcode_name:                      \
    BuildAndSendApcfCmd<android_emb::struct_name##Writer,            \
                        android_emb::struct_name::MinSizeInBytes()>( \
        controller, sub_opcode, filter_index, ##__VA_ARGS__);        \
    break;

  switch (sub_opcode) {
    SEND_APCF_ADD_CMD(SET_FILTERING_PARAMETERS,
                      LEApcfSetFilteringParametersCommand)
    SEND_APCF_ADD_CMD(BROADCAST_ADDRESS, LEApcfBroadcastAddressCommand)
    SEND_APCF_ADD_CMD(SERVICE_UUID, LEApcfServiceUUID16Command)
    SEND_APCF_ADD_CMD(SOLICITATION_UUID, LEApcfSolicitationUUID16Command)
    SEND_APCF_ADD_CMD(
        LOCAL_NAME, LEApcfLocalNameCommand, static_cast<uint8_t>(0))
    SEND_APCF_ADD_CMD(MANUFACTURER_DATA,
                      LEApcfManufacturerDataCommand,
                      static_cast<uint8_t>(0))
    SEND_APCF_ADD_CMD(
        SERVICE_DATA, LEApcfServiceDataCommand, static_cast<uint8_t>(0))
    SEND_APCF_ADD_CMD(AD_TYPE_FILTER, LEApcfAdTypeCommand)
    case android_emb::ApcfSubOpcode::ENABLE:
    case android_emb::ApcfSubOpcode::TRANSPORT_DISCOVERY_DATA:
    case android_emb::ApcfSubOpcode::READ_EXTENDED_FEATURES:
      PW_CRASH("Unsupported sub-opcode for addition");
  }
#undef SEND_APCF_ADD_CMD
}

const std::vector<android_emb::ApcfSubOpcode> kApcfAddSubOpcodes = {
    android_emb::ApcfSubOpcode::SET_FILTERING_PARAMETERS,
    android_emb::ApcfSubOpcode::BROADCAST_ADDRESS,
    android_emb::ApcfSubOpcode::SERVICE_UUID,
    android_emb::ApcfSubOpcode::SOLICITATION_UUID,
    android_emb::ApcfSubOpcode::LOCAL_NAME,
    android_emb::ApcfSubOpcode::MANUFACTURER_DATA,
    android_emb::ApcfSubOpcode::SERVICE_DATA,
    android_emb::ApcfSubOpcode::AD_TYPE_FILTER,
};

}  // namespace

TEST_F(FakeControllerTest, TestApcfAllAdditionMethods) {
  FakeController controller(dispatcher());

  FakeController::Settings settings;
  settings.max_apcf_filters = 10;
  settings.ApplyAndroidVendorExtensionDefaults();
  controller.set_settings(settings);

  int event_cb_count = 0;
  android_emb::ApcfSubOpcode expected_sub_opcode;
  uint8_t expected_available_spaces = 0;

  controller.SetEventFunction([&](pw::span<const std::byte> packet_bytes) {
    auto header_view = pw::bluetooth::emboss::MakeEventHeaderView(
        packet_bytes.data(), packet_bytes.size());
    if (header_view.event_code_uint().Read() !=
        hci_spec::kCommandCompleteEventCode) {
      return;
    }

    auto command_complete_view =
        pw::bluetooth::emboss::MakeCommandCompleteEventView(
            packet_bytes.data(), packet_bytes.size());
    if (command_complete_view.command_opcode().Read() !=
        pwemb::OpCode::ANDROID_APCF) {
      return;
    }

    auto apcf_view = android_emb::MakeLEApcfCommandCompleteEventView(
        packet_bytes.data(), packet_bytes.size());

    EXPECT_EQ(apcf_view.status().Read(), pwemb::StatusCode::SUCCESS);
    EXPECT_EQ(apcf_view.sub_opcode().Read(), expected_sub_opcode);
    EXPECT_EQ(apcf_view.available_spaces().Read(), expected_available_spaces);
    ++event_cb_count;
  });

  int expected_event_cb_count = 0;
  expected_available_spaces = 9;
  for (auto sub_opcode : kApcfAddSubOpcodes) {
    expected_sub_opcode = sub_opcode;
    SendAddFilterCommand(controller, sub_opcode, /*filter_index=*/1);
    RunUntilIdle();
    EXPECT_EQ(event_cb_count, ++expected_event_cb_count);
  }

  expected_available_spaces = 8;
  for (auto sub_opcode : {android_emb::ApcfSubOpcode::SET_FILTERING_PARAMETERS,
                          android_emb::ApcfSubOpcode::LOCAL_NAME}) {
    expected_sub_opcode = sub_opcode;
    SendAddFilterCommand(controller, sub_opcode, /*filter_index=*/2);
    RunUntilIdle();
    EXPECT_EQ(event_cb_count, ++expected_event_cb_count);
  }
}

TEST_F(FakeControllerTest, TestApcfAvailableFiltersUnderflow) {
  FakeController controller(dispatcher());

  int event_cb_count = 0;
  android_emb::ApcfSubOpcode expected_sub_opcode;

  controller.SetEventFunction([&](pw::span<const std::byte> packet_bytes) {
    auto header_view = pw::bluetooth::emboss::MakeEventHeaderView(
        packet_bytes.data(), packet_bytes.size());
    if (header_view.event_code_uint().Read() !=
        hci_spec::kCommandCompleteEventCode) {
      return;
    }

    auto command_complete_view =
        pw::bluetooth::emboss::MakeCommandCompleteEventView(
            packet_bytes.data(), packet_bytes.size());
    if (command_complete_view.command_opcode().Read() !=
        pwemb::OpCode::ANDROID_APCF) {
      return;
    }

    auto apcf_view = android_emb::MakeLEApcfCommandCompleteEventView(
        packet_bytes.data(), packet_bytes.size());

    EXPECT_EQ(apcf_view.status().Read(), pwemb::StatusCode::SUCCESS);
    EXPECT_EQ(apcf_view.sub_opcode().Read(), expected_sub_opcode);

    // available_spaces should be 0, not 255 (underflow)
    EXPECT_EQ(apcf_view.available_spaces().Read(), 0);

    ++event_cb_count;
  });

  int expected_event_cb_count = 0;
  for (auto sub_opcode : kApcfAddSubOpcodes) {
    expected_sub_opcode = sub_opcode;
    SendAddFilterCommand(controller, sub_opcode, /*filter_index=*/1);
    RunUntilIdle();
    EXPECT_EQ(event_cb_count, ++expected_event_cb_count);
  }
}

namespace {

const DeviceAddress kLeAddr1(DeviceAddress::Type::kLEPublic,
                             {0x01, 0x02, 0x03, 0x04, 0x05, 0x06});
const DeviceAddress kLeAddr2(DeviceAddress::Type::kLEPublic,
                             {0x11, 0x12, 0x13, 0x14, 0x15, 0x16});
const DeviceAddress kLeRandomAddr(DeviceAddress::Type::kLERandom,
                                  {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF});
const DeviceAddress kBrEdrAddr1(DeviceAddress::Type::kBREDR,
                                {0x21, 0x22, 0x23, 0x24, 0x25, 0x26});
const DeviceAddress kBrEdrAddr2(DeviceAddress::Type::kBREDR,
                                {0x31, 0x32, 0x33, 0x34, 0x35, 0x36});

void SendEmptyCmd(FakeController& controller, hci_spec::OpCode opcode) {
  controller.SendCommand(EmptyCommandPacket(opcode).subspan());
}

void SendCmd(FakeController& controller, const ByteBuffer& packet) {
  controller.SendCommand(packet.subspan());
}

class EventRecorder {
 public:
  explicit EventRecorder(FakeController& controller) {
    controller.SetEventFunction([this](pw::span<const std::byte> bytes) {
      events_.emplace_back(BufferView(bytes));
    });
  }

  void Clear() { events_.clear(); }
  const std::vector<DynamicByteBuffer>& events() const { return events_; }

  const DynamicByteBuffer* LastCommandCompleteEvent(
      pwemb::OpCode opcode) const {
    for (auto it = events_.rbegin(); it != events_.rend(); ++it) {
      auto header = pwemb::MakeEventHeaderView(it->data(), it->size());
      if (header.event_code_uint().Read() !=
          hci_spec::kCommandCompleteEventCode) {
        continue;
      }
      if (pwemb::MakeCommandCompleteEventView(it->data(), it->size())
              .command_opcode()
              .Read() == opcode) {
        return &(*it);
      }
    }
    return nullptr;
  }

  template <typename ViewT>
  std::optional<ViewT> LastCommandCompleteView(pwemb::OpCode opcode) const {
    const DynamicByteBuffer* evt = LastCommandCompleteEvent(opcode);
    if (!evt) {
      return std::nullopt;
    }
    return ViewT(evt->data(), evt->size());
  }

  std::optional<pwemb::StatusCode> LastCommandCompleteStatus(
      pwemb::OpCode opcode) const {
    auto view =
        LastCommandCompleteView<pwemb::SimpleCommandCompleteEventView>(opcode);
    return view ? std::make_optional(view->status().Read()) : std::nullopt;
  }

  std::optional<pwemb::StatusCode> LastCommandStatus(
      pwemb::OpCode opcode) const {
    for (auto it = events_.rbegin(); it != events_.rend(); ++it) {
      auto header = pwemb::MakeEventHeaderView(it->data(), it->size());
      if (header.event_code_uint().Read() !=
          hci_spec::kCommandStatusEventCode) {
        continue;
      }
      auto cs = pwemb::MakeCommandStatusEventView(it->data(), it->size());
      if (cs.command_opcode_enum().Read() == opcode) {
        return cs.status().Read();
      }
    }
    return std::nullopt;
  }

  size_t CountEventCode(hci_spec::EventCode event_code) const {
    size_t count = 0;
    for (const auto& evt : events_) {
      if (pwemb::MakeEventHeaderView(evt.data(), evt.size())
              .event_code_uint()
              .Read() == event_code) {
        ++count;
      }
    }
    return count;
  }

  bool HasEventCode(hci_spec::EventCode event_code) const {
    return CountEventCode(event_code) > 0;
  }

 private:
  std::vector<DynamicByteBuffer> events_;
};

hci::CommandPacket MakeLeScanEnableCommand(
    pwemb::GenericEnableParam enable,
    pwemb::GenericEnableParam filter_duplicates) {
  auto cmd = hci::CommandPacket::New<pwemb::LESetScanEnableCommandWriter>(
      pwemb::OpCode::LE_SET_SCAN_ENABLE);
  cmd.view_t().le_scan_enable().Write(enable);
  cmd.view_t().filter_duplicates().Write(filter_duplicates);
  return cmd;
}

hci::CommandPacket MakeLeExtendedScanEnableCommand(
    pwemb::GenericEnableParam enable,
    pwemb::LEExtendedDuplicateFilteringOption filter_duplicates) {
  auto cmd =
      hci::CommandPacket::New<pwemb::LESetExtendedScanEnableCommandWriter>(
          pwemb::OpCode::LE_SET_EXTENDED_SCAN_ENABLE);
  cmd.view_t().scanning_enabled().Write(enable);
  cmd.view_t().filter_duplicates().Write(filter_duplicates);
  return cmd;
}

hci::CommandPacket MakeInquiryCommand(uint8_t inquiry_length,
                                      uint8_t num_responses = 0) {
  auto cmd = hci::CommandPacket::New<pwemb::InquiryCommandWriter>(
      pwemb::OpCode::INQUIRY);
  cmd.view_t().lap().Write(pwemb::InquiryAccessCode::GIAC);
  cmd.view_t().inquiry_length().Write(inquiry_length);
  cmd.view_t().num_responses().Write(num_responses);
  return cmd;
}

hci::CommandPacket MakeSetExtendedAdvParamsCommand(
    hci_spec::AdvertisingHandle handle) {
  auto packet = hci::CommandPacket::New<
      pwemb::LESetExtendedAdvertisingParametersV1CommandWriter>(
      hci_spec::kLESetExtendedAdvertisingParameters);
  auto view = packet.view_t();
  view.advertising_handle().Write(handle);
  view.advertising_event_properties().connectable().Write(true);
  view.advertising_event_properties().scannable().Write(true);
  view.advertising_event_properties().use_legacy_pdus().Write(true);
  view.primary_advertising_interval_min().Write(
      hci_spec::kLEExtendedAdvertisingIntervalMin);
  view.primary_advertising_interval_max().Write(
      hci_spec::kLEExtendedAdvertisingIntervalMin + 1);
  view.primary_advertising_channel_map().channel_37().Write(true);
  view.own_address_type().Write(pwemb::LEOwnAddressType::PUBLIC);
  view.primary_advertising_phy().Write(pwemb::LEPrimaryAdvertisingPHY::LE_1M);
  view.advertising_tx_power().Write(
      hci_spec::kLEExtendedAdvertisingTxPowerNoPreference);
  return packet;
}

hci::CommandPacket MakeLeCreateConnectionCommand(const DeviceAddress& addr) {
  auto cmd = hci::CommandPacket::New<pwemb::LECreateConnectionCommandWriter>(
      hci_spec::kLECreateConnection);
  cmd.view_t().le_scan_interval().Write(0x0020);
  cmd.view_t().le_scan_window().Write(0x0010);
  cmd.view_t().initiator_filter_policy().Write(
      pwemb::GenericEnableParam::DISABLE);
  cmd.view_t().peer_address_type().Write(pwemb::LEAddressType::PUBLIC);
  cmd.view_t().peer_address().CopyFrom(addr.value().view());
  cmd.view_t().own_address_type().Write(pwemb::LEOwnAddressType::PUBLIC);
  cmd.view_t().connection_interval_min().Write(
      hci_spec::defaults::kLEConnectionIntervalMin);
  cmd.view_t().connection_interval_max().Write(
      hci_spec::defaults::kLEConnectionIntervalMax);
  cmd.view_t().max_latency().Write(0);
  cmd.view_t().supervision_timeout().Write(
      hci_spec::defaults::kLESupervisionTimeout);
  cmd.view_t().min_connection_event_length().Write(0);
  cmd.view_t().max_connection_event_length().Write(0);
  return cmd;
}

}  // namespace

TEST_F(FakeControllerTest,
       DisablingLegacyScanCancelsPendingAdvertisingReportsTask) {
  FakeController controller(dispatcher());
  EventRecorder recorder(controller);
  controller.AddPeer(std::make_unique<FakePeer>(kLeAddr1, dispatcher()));

  SendCmd(controller,
          MakeLeScanEnableCommand(pwemb::GenericEnableParam::ENABLE,
                                  pwemb::GenericEnableParam::DISABLE)
              .data());
  SendCmd(controller,
          MakeLeScanEnableCommand(pwemb::GenericEnableParam::DISABLE,
                                  pwemb::GenericEnableParam::DISABLE)
              .data());
  SendCmd(controller,
          MakeLeScanEnableCommand(pwemb::GenericEnableParam::ENABLE,
                                  pwemb::GenericEnableParam::ENABLE)
              .data());
  RunUntilIdle();

  // Only the two scan-enable rounds emit reports; the stale recurring task
  // from the first enable was cancelled.
  EXPECT_EQ(recorder.CountEventCode(hci_spec::kLEMetaEventCode), 2u);
}

TEST_F(FakeControllerTest,
       DisablingExtendedScanCancelsPendingAdvertisingReportsTask) {
  FakeController controller(dispatcher());
  EventRecorder recorder(controller);
  controller.AddPeer(std::make_unique<FakePeer>(kLeAddr1, dispatcher()));

  SendCmd(controller,
          MakeLeExtendedScanEnableCommand(
              pwemb::GenericEnableParam::ENABLE,
              pwemb::LEExtendedDuplicateFilteringOption::DISABLED)
              .data());
  SendCmd(controller,
          MakeLeExtendedScanEnableCommand(
              pwemb::GenericEnableParam::DISABLE,
              pwemb::LEExtendedDuplicateFilteringOption::DISABLED)
              .data());
  SendCmd(controller,
          MakeLeExtendedScanEnableCommand(
              pwemb::GenericEnableParam::ENABLE,
              pwemb::LEExtendedDuplicateFilteringOption::ENABLED)
              .data());
  RunUntilIdle();

  EXPECT_EQ(recorder.CountEventCode(hci_spec::kLEMetaEventCode), 2u);
}

TEST_F(FakeControllerTest,
       EnablingDuplicateFilteringCancelsPendingAdvertisingReportsTask) {
  FakeController controller(dispatcher());
  EventRecorder recorder(controller);
  controller.AddPeer(std::make_unique<FakePeer>(kLeAddr1, dispatcher()));

  SendCmd(controller,
          MakeLeScanEnableCommand(pwemb::GenericEnableParam::ENABLE,
                                  pwemb::GenericEnableParam::DISABLE)
              .data());
  SendCmd(controller,
          MakeLeScanEnableCommand(pwemb::GenericEnableParam::ENABLE,
                                  pwemb::GenericEnableParam::ENABLE)
              .data());
  RunUntilIdle();

  // Toggling filter_duplicates false -> true while scanning remains enabled
  // cancels the previously queued recurring task instead of emitting a third
  // report.
  EXPECT_EQ(recorder.CountEventCode(hci_spec::kLEMetaEventCode), 2u);
}

TEST_F(FakeControllerTest, OverlappingInquiryCancelsPriorInquiryCompleteTask) {
  FakeController controller(dispatcher());
  EventRecorder recorder(controller);

  // Start a 1.28 s inquiry, then start a 5.12 s inquiry before the first
  // expires.
  SendCmd(controller, MakeInquiryCommand(/*inquiry_length=*/1).data());
  RunFor(std::chrono::milliseconds(640));
  SendCmd(controller, MakeInquiryCommand(/*inquiry_length=*/4).data());

  // Advance past the first inquiry's 1.28 s deadline; the cancelled task must
  // not emit an InquiryComplete event.
  RunFor(std::chrono::milliseconds(1280));
  EXPECT_EQ(recorder.CountEventCode(hci_spec::kInquiryCompleteEventCode), 0u);

  // Advance to the second inquiry's 5.12 s deadline.
  RunFor(std::chrono::milliseconds(3840));
  EXPECT_EQ(recorder.CountEventCode(hci_spec::kInquiryCompleteEventCode), 1u);
}

TEST_F(FakeControllerTest, DestroyingControllerCancelsPendingSmartTasks) {
  auto controller = std::make_unique<FakeController>(dispatcher());
  EventRecorder recorder(*controller);
  controller->AddPeer(std::make_unique<FakePeer>(kLeAddr1, dispatcher()));

  // Start inquiry and run until idle so OnInquiry() executes and schedules
  // inquiry_complete_task_ for 1.28 s from now.
  SendCmd(*controller, MakeInquiryCommand(/*inquiry_length=*/1).data());
  RunUntilIdle();
  ASSERT_EQ(recorder.LastCommandStatus(pwemb::OpCode::INQUIRY),
            pwemb::StatusCode::SUCCESS);
  ASSERT_EQ(recorder.CountEventCode(hci_spec::kInquiryCompleteEventCode), 0u);

  // Start LE scanning without duplicate filtering so OnLESetScanEnable()
  // executes SendAdvertisingReports() and posts send_advertising_reports_task_,
  // then destroy the controller in a FIFO task posted right after the command
  // (before the re-posted send_advertising_reports_task_ executes).
  SendCmd(*controller,
          MakeLeScanEnableCommand(pwemb::GenericEnableParam::ENABLE,
                                  pwemb::GenericEnableParam::DISABLE)
              .data());
  bool destroyed = false;
  pw::async::Task destroy_task(
      [&](pw::async::Context /*ctx*/, pw::Status status) {
        ASSERT_TRUE(status.ok());
        ASSERT_TRUE(controller->le_scan_state().enabled);
        ASSERT_FALSE(controller->le_scan_state().filter_duplicates);
        recorder.Clear();
        controller.reset();
        destroyed = true;
      });
  dispatcher().Post(destroy_task);

  RunUntilIdle();
  ASSERT_TRUE(destroyed);
  RunFor(std::chrono::milliseconds(1280));

  EXPECT_TRUE(recorder.events().empty());
}

namespace {

std::optional<pwemb::StatusCode> CaptureCommandCompleteStatus(
    FakeController& controller,
    pwemb::OpCode expected_opcode,
    pw::Callback<void()> send_fn,
    pw::Callback<void()> run_until_idle) {
  std::optional<pwemb::StatusCode> status;
  controller.SetEventFunction([&](pw::span<const std::byte> packet_bytes) {
    auto header_view = pwemb::MakeEventHeaderView(
        reinterpret_cast<const uint8_t*>(packet_bytes.data()),
        packet_bytes.size());
    if (header_view.event_code_uint().Read() !=
        hci_spec::kCommandCompleteEventCode) {
      return;
    }
    auto cmd_complete = pwemb::MakeSimpleCommandCompleteEventView(
        reinterpret_cast<const uint8_t*>(packet_bytes.data()),
        packet_bytes.size());
    if (cmd_complete.command_complete().command_opcode().Read() ==
        expected_opcode) {
      status = cmd_complete.status().Read();
    }
  });
  send_fn();
  run_until_idle();
  controller.SetEventFunction(nullptr);
  return status;
}

}  // namespace

TEST_F(FakeControllerTest,
       ExtendedAdvertisingParamsRejectsAnonymousWithLegacyPdus) {
  FakeController controller(dispatcher());
  FakeController::Settings settings;
  settings.ApplyExtendedLEConfig();
  controller.set_settings(settings);

  auto cmd = LESetExtendedAdvertisingParametersV1CommandPacket({
      .use_legacy_pdus = true,
      .anonymous_advertising = true,
  });
  auto status = CaptureCommandCompleteStatus(
      controller,
      pwemb::OpCode::LE_SET_EXTENDED_ADVERTISING_PARAMETERS_V1,
      [&] { controller.SendCommand(cmd.subspan()); },
      [&] { RunUntilIdle(); });
  EXPECT_EQ(status, pwemb::StatusCode::INVALID_HCI_COMMAND_PARAMETERS);
}

TEST_F(FakeControllerTest,
       ExtendedAdvertisingParamsRejectsAnonymousConnectable) {
  FakeController controller(dispatcher());
  FakeController::Settings settings;
  settings.ApplyExtendedLEConfig();
  controller.set_settings(settings);

  auto cmd = LESetExtendedAdvertisingParametersV1CommandPacket({
      .connectable = true,
      .anonymous_advertising = true,
  });
  auto status = CaptureCommandCompleteStatus(
      controller,
      pwemb::OpCode::LE_SET_EXTENDED_ADVERTISING_PARAMETERS_V1,
      [&] { controller.SendCommand(cmd.subspan()); },
      [&] { RunUntilIdle(); });
  EXPECT_EQ(status, pwemb::StatusCode::INVALID_HCI_COMMAND_PARAMETERS);
}

TEST_F(FakeControllerTest, ExtendedAdvertisingParamsRejectsAnonymousScannable) {
  FakeController controller(dispatcher());
  FakeController::Settings settings;
  settings.ApplyExtendedLEConfig();
  controller.set_settings(settings);

  auto cmd = LESetExtendedAdvertisingParametersV1CommandPacket({
      .scannable = true,
      .anonymous_advertising = true,
  });
  auto status = CaptureCommandCompleteStatus(
      controller,
      pwemb::OpCode::LE_SET_EXTENDED_ADVERTISING_PARAMETERS_V1,
      [&] { controller.SendCommand(cmd.subspan()); },
      [&] { RunUntilIdle(); });
  EXPECT_EQ(status, pwemb::StatusCode::INVALID_HCI_COMMAND_PARAMETERS);
}

TEST_F(FakeControllerTest, ExtendedAdvertisingParamsAllowsAnonymousDirected) {
  FakeController controller(dispatcher());
  FakeController::Settings settings;
  settings.ApplyExtendedLEConfig();
  controller.set_settings(settings);

  auto cmd = LESetExtendedAdvertisingParametersV1CommandPacket({
      .directed = true,
      .anonymous_advertising = true,
  });
  auto status = CaptureCommandCompleteStatus(
      controller,
      pwemb::OpCode::LE_SET_EXTENDED_ADVERTISING_PARAMETERS_V1,
      [&] { controller.SendCommand(cmd.subspan()); },
      [&] { RunUntilIdle(); });
  EXPECT_EQ(status, pwemb::StatusCode::SUCCESS);
  EXPECT_TRUE(controller.extended_advertising_state(1)
                  .properties.anonymous_advertising);
  EXPECT_TRUE(controller.extended_advertising_state(1).properties.directed);
}

TEST_F(FakeControllerTest,
       ExtendedAdvertisingParamsAllowsAnonymousWithIncludeTxPower) {
  FakeController controller(dispatcher());
  FakeController::Settings settings;
  settings.ApplyExtendedLEConfig();
  controller.set_settings(settings);

  auto cmd = LESetExtendedAdvertisingParametersV1CommandPacket({
      .anonymous_advertising = true,
      .include_tx_power = true,
  });
  auto status = CaptureCommandCompleteStatus(
      controller,
      pwemb::OpCode::LE_SET_EXTENDED_ADVERTISING_PARAMETERS_V1,
      [&] { controller.SendCommand(cmd.subspan()); },
      [&] { RunUntilIdle(); });
  EXPECT_EQ(status, pwemb::StatusCode::SUCCESS);
  EXPECT_TRUE(controller.extended_advertising_state(1)
                  .properties.anonymous_advertising);
  EXPECT_TRUE(
      controller.extended_advertising_state(1).properties.include_tx_power);
}

TEST_F(FakeControllerTest,
       ExtendedAdvertisingEnableIgnoresOwnAddressForUndirectedAnonymous) {
  FakeController controller(dispatcher());
  FakeController::Settings settings;
  settings.ApplyExtendedLEConfig();
  controller.set_settings(settings);

  auto params_cmd = LESetExtendedAdvertisingParametersV1CommandPacket({
      .anonymous_advertising = true,
      .own_address_type = pwemb::LEOwnAddressType::RANDOM,
  });
  auto params_status = CaptureCommandCompleteStatus(
      controller,
      pwemb::OpCode::LE_SET_EXTENDED_ADVERTISING_PARAMETERS_V1,
      [&] { controller.SendCommand(params_cmd.subspan()); },
      [&] { RunUntilIdle(); });
  ASSERT_EQ(params_status, pwemb::StatusCode::SUCCESS);

  auto enable_cmd = LESetExtendedAdvertisingEnableCommandPacket(
      /*handle=*/1, pwemb::GenericEnableParam::ENABLE);
  auto enable_status = CaptureCommandCompleteStatus(
      controller,
      pwemb::OpCode::LE_SET_EXTENDED_ADVERTISING_ENABLE,
      [&] { controller.SendCommand(enable_cmd.subspan()); },
      [&] { RunUntilIdle(); });
  EXPECT_EQ(enable_status, pwemb::StatusCode::SUCCESS);
  EXPECT_TRUE(controller.extended_advertising_state(1).enabled);
}

TEST_F(FakeControllerTest,
       ExtendedAdvertisingEnableRequiresRandomAddressWhenNotAnonymous) {
  FakeController controller(dispatcher());
  FakeController::Settings settings;
  settings.ApplyExtendedLEConfig();
  controller.set_settings(settings);

  auto params_cmd = LESetExtendedAdvertisingParametersV1CommandPacket({
      .anonymous_advertising = false,
      .own_address_type = pwemb::LEOwnAddressType::RANDOM,
  });
  auto params_status = CaptureCommandCompleteStatus(
      controller,
      pwemb::OpCode::LE_SET_EXTENDED_ADVERTISING_PARAMETERS_V1,
      [&] { controller.SendCommand(params_cmd.subspan()); },
      [&] { RunUntilIdle(); });
  ASSERT_EQ(params_status, pwemb::StatusCode::SUCCESS);

  auto enable_cmd = LESetExtendedAdvertisingEnableCommandPacket(
      /*handle=*/1, pwemb::GenericEnableParam::ENABLE);
  auto enable_status = CaptureCommandCompleteStatus(
      controller,
      pwemb::OpCode::LE_SET_EXTENDED_ADVERTISING_ENABLE,
      [&] { controller.SendCommand(enable_cmd.subspan()); },
      [&] { RunUntilIdle(); });
  EXPECT_EQ(enable_status, pwemb::StatusCode::INVALID_HCI_COMMAND_PARAMETERS);
  EXPECT_FALSE(controller.extended_advertising_state(1).enabled);
}

TEST_F(FakeControllerTest,
       ExtendedScanResponseDataRejectedForAnonymousAdvertising) {
  FakeController controller(dispatcher());
  FakeController::Settings settings;
  settings.ApplyExtendedLEConfig();
  controller.set_settings(settings);

  auto params_cmd = LESetExtendedAdvertisingParametersV1CommandPacket({
      .anonymous_advertising = true,
  });
  auto params_status = CaptureCommandCompleteStatus(
      controller,
      pwemb::OpCode::LE_SET_EXTENDED_ADVERTISING_PARAMETERS_V1,
      [&] { controller.SendCommand(params_cmd.subspan()); },
      [&] { RunUntilIdle(); });
  ASSERT_EQ(params_status, pwemb::StatusCode::SUCCESS);

  const std::array<uint8_t, 2> kScanRspData = {0x01, 0x02};
  auto scan_rsp_cmd =
      LESetExtendedScanResponseDataCommandPacket(/*handle=*/1, kScanRspData);

  auto scan_rsp_status = CaptureCommandCompleteStatus(
      controller,
      pwemb::OpCode::LE_SET_EXTENDED_SCAN_RESPONSE_DATA,
      [&] { controller.SendCommand(scan_rsp_cmd.subspan()); },
      [&] { RunUntilIdle(); });
  EXPECT_EQ(scan_rsp_status, pwemb::StatusCode::INVALID_HCI_COMMAND_PARAMETERS);
}

TEST_F(FakeControllerTest, ResetClearsBrEdrStateAndCancelsPendingInquiry) {
  FakeController controller(dispatcher());
  EventRecorder recorder(controller);

  int params_cb_count = 0;
  controller.set_controller_parameters_callback([&] { ++params_cb_count; });

  auto write_name = hci::CommandPacket::New<pwemb::WriteLocalNameCommandWriter>(
      hci_spec::kWriteLocalName);
  const char kName[] = "SapphireDevice";
  std::memcpy(write_name.view_t().local_name().BackingStorage().data(),
              kName,
              sizeof(kName));
  SendCmd(controller, write_name.data());

  auto write_cod =
      hci::CommandPacket::New<pwemb::WriteClassOfDeviceCommandWriter>(
          hci_spec::kWriteClassOfDevice);
  write_cod.view_t().class_of_device().BackingStorage().WriteUInt(0x200404);
  SendCmd(controller, write_cod.data());

  SendCmd(controller, WriteScanEnable(0x03));
  SendCmd(controller, WritePageScanActivityPacket(0x1000, 0x0040));
  SendCmd(controller, WritePageScanTypePacket(0x01));

  auto write_inq =
      hci::CommandPacket::New<pwemb::WriteInquiryModeCommandWriter>(
          hci_spec::kWriteInquiryMode);
  write_inq.view_t().inquiry_mode().Write(pwemb::InquiryMode::RSSI);
  SendCmd(controller, write_inq.data());
  SendCmd(controller, InquiryCommandPacket(/*inquiry_length=*/8));
  RunUntilIdle();

  ASSERT_EQ(controller.local_name(), "SapphireDevice");
  ASSERT_EQ(controller.device_class(), DeviceClass(0x200404));
  ASSERT_EQ(params_cb_count, 2);

  // Send HCI_Reset and advance past inquiry timeout; InquiryComplete must be
  // cancelled and controller_parameters_cb_ must not fire spuriously.
  recorder.Clear();
  SendEmptyCmd(controller, hci_spec::kReset);
  RunFor(std::chrono::seconds(15));

  EXPECT_EQ(recorder.LastCommandCompleteStatus(pwemb::OpCode::RESET),
            pwemb::StatusCode::SUCCESS);
  EXPECT_FALSE(recorder.HasEventCode(hci_spec::kInquiryCompleteEventCode));
  EXPECT_EQ(params_cb_count, 2);
  EXPECT_TRUE(controller.local_name().empty());
  EXPECT_EQ(controller.device_class(), DeviceClass());

  // Verify BR/EDR parameters reverted to defaults via HCI Read commands.
  recorder.Clear();
  SendEmptyCmd(controller, hci_spec::kReadLocalName);
  SendEmptyCmd(controller, hci_spec::kReadScanEnable);
  SendEmptyCmd(controller, hci_spec::kReadPageScanActivity);
  SendEmptyCmd(controller, hci_spec::kReadPageScanType);
  SendEmptyCmd(controller, hci_spec::kReadInquiryMode);
  RunUntilIdle();

  auto name_view = recorder.LastCommandCompleteView<
      pwemb::ReadLocalNameCommandCompleteEventView>(
      pwemb::OpCode::READ_LOCAL_NAME);
  ASSERT_TRUE(name_view.has_value());
  EXPECT_EQ(name_view->local_name().BackingStorage().data()[0], '\0');

  auto scan_view = recorder.LastCommandCompleteView<
      pwemb::ReadScanEnableCommandCompleteEventView>(
      pwemb::OpCode::READ_SCAN_ENABLE);
  ASSERT_TRUE(scan_view.has_value());
  EXPECT_EQ(scan_view->scan_enable().BackingStorage().ReadUInt(), 0x00u);

  auto activity_view = recorder.LastCommandCompleteView<
      pwemb::ReadPageScanActivityCommandCompleteEventView>(
      pwemb::OpCode::READ_PAGE_SCAN_ACTIVITY);
  ASSERT_TRUE(activity_view.has_value());
  EXPECT_EQ(activity_view->page_scan_interval().Read(), 0x0800u);
  EXPECT_EQ(activity_view->page_scan_window().Read(), 0x0012u);

  auto type_view = recorder.LastCommandCompleteView<
      pwemb::ReadPageScanTypeCommandCompleteEventView>(
      pwemb::OpCode::READ_PAGE_SCAN_TYPE);
  ASSERT_TRUE(type_view.has_value());
  EXPECT_EQ(type_view->page_scan_type().Read(),
            pwemb::PageScanType::STANDARD_SCAN);

  auto inq_view = recorder.LastCommandCompleteView<
      pwemb::ReadInquiryModeCommandCompleteEventView>(
      pwemb::OpCode::READ_INQUIRY_MODE);
  ASSERT_TRUE(inq_view.has_value());
  EXPECT_EQ(inq_view->inquiry_mode().Read(), pwemb::InquiryMode::STANDARD);
}

TEST_F(FakeControllerTest, ResetClearsLegacyLeAdvertisingAndScanningState) {
  FakeController controller(dispatcher());
  EventRecorder recorder(controller);

  int adv_cb_count = 0;
  int scan_cb_count = 0;
  controller.set_advertising_state_callback([&] { ++adv_cb_count; });
  controller.set_scan_state_callback([&](bool) { ++scan_cb_count; });
  controller.AddPeer(std::make_unique<FakePeer>(kLeAddr1, dispatcher()));

  auto set_rand =
      hci::CommandPacket::New<pwemb::LESetRandomAddressCommandWriter>(
          hci_spec::kLESetRandomAddress);
  set_rand.view_t().random_address().CopyFrom(kLeRandomAddr.value().view());
  SendCmd(controller, set_rand.data());

  auto adv_params =
      hci::CommandPacket::New<pwemb::LESetAdvertisingParametersCommandWriter>(
          hci_spec::kLESetAdvertisingParameters);
  adv_params.view_t().advertising_interval_min().Write(
      hci_spec::kLEAdvertisingIntervalMin);
  adv_params.view_t().advertising_interval_max().Write(
      hci_spec::kLEAdvertisingIntervalMin + 1);
  adv_params.view_t().adv_type().Write(
      pwemb::LEAdvertisingType::CONNECTABLE_AND_SCANNABLE_UNDIRECTED);
  adv_params.view_t().own_address_type().Write(pwemb::LEOwnAddressType::RANDOM);
  SendCmd(controller, adv_params.data());

  auto adv_data =
      hci::CommandPacket::New<pwemb::LESetAdvertisingDataCommandWriter>(
          hci_spec::kLESetAdvertisingData);
  adv_data.view_t().advertising_data_length().Write(2);
  adv_data.view_t().advertising_data().BackingStorage().data()[0] = 0x01;
  SendCmd(controller, adv_data.data());

  auto scan_rsp =
      hci::CommandPacket::New<pwemb::LESetScanResponseDataCommandWriter>(
          hci_spec::kLESetScanResponseData);
  scan_rsp.view_t().scan_response_data_length().Write(2);
  scan_rsp.view_t().scan_response_data().BackingStorage().data()[0] = 0x03;
  SendCmd(controller, scan_rsp.data());

  auto adv_enable =
      hci::CommandPacket::New<pwemb::LESetAdvertisingEnableCommandWriter>(
          hci_spec::kLESetAdvertisingEnable);
  adv_enable.view_t().advertising_enable().Write(
      pwemb::GenericEnableParam::ENABLE);
  SendCmd(controller, adv_enable.data());

  auto scan_params =
      hci::CommandPacket::New<pwemb::LESetScanParametersCommandWriter>(
          hci_spec::kLESetScanParameters);
  scan_params.view_t().le_scan_type().Write(pwemb::LEScanType::ACTIVE);
  scan_params.view_t().le_scan_interval().Write(0x0020);
  scan_params.view_t().le_scan_window().Write(0x0010);
  scan_params.view_t().own_address_type().Write(
      pwemb::LEOwnAddressType::RANDOM);
  scan_params.view_t().scanning_filter_policy().Write(
      pwemb::LEScanFilterPolicy::BASIC_FILTERED);
  SendCmd(controller, scan_params.data());

  SendCmd(controller,
          MakeLeScanEnableCommand(pwemb::GenericEnableParam::ENABLE,
                                  pwemb::GenericEnableParam::ENABLE)
              .data());
  RunUntilIdle();

  ASSERT_TRUE(controller.legacy_advertising_state().enabled);
  ASSERT_TRUE(controller.le_scan_state().enabled);
  ASSERT_EQ(controller.advertising_procedure(),
            FakeController::ExtendedOperationType::kLegacy);
  ASSERT_EQ(controller.scan_procedure(),
            FakeController::ExtendedOperationType::kLegacy);
  const int adv_cb_before_reset = adv_cb_count;
  const int scan_cb_before_reset = scan_cb_count;

  recorder.Clear();
  SendEmptyCmd(controller, hci_spec::kReset);
  RunUntilIdle();

  EXPECT_EQ(recorder.LastCommandCompleteStatus(pwemb::OpCode::RESET),
            pwemb::StatusCode::SUCCESS);
  EXPECT_EQ(adv_cb_count, adv_cb_before_reset);
  EXPECT_EQ(scan_cb_count, scan_cb_before_reset);

  const auto& adv = controller.legacy_advertising_state();
  EXPECT_FALSE(adv.enabled);
  EXPECT_TRUE(adv.enable_history.empty());
  EXPECT_FALSE(adv.random_address.has_value());
  EXPECT_EQ(adv.own_address_type, pwemb::LEOwnAddressType::PUBLIC);
  EXPECT_EQ(adv.interval_min, 0u);
  EXPECT_EQ(adv.interval_max, 0u);
  EXPECT_EQ(adv.data_length, 0u);
  EXPECT_EQ(adv.scan_rsp_length, 0u);
  EXPECT_FALSE(adv.properties.connectable);
  EXPECT_FALSE(adv.properties.scannable);

  const auto& scan = controller.le_scan_state();
  EXPECT_FALSE(scan.enabled);
  EXPECT_EQ(scan.scan_type, pwemb::LEScanType::PASSIVE);
  EXPECT_EQ(scan.own_address_type, pwemb::LEOwnAddressType::PUBLIC);
  EXPECT_EQ(scan.filter_policy, pwemb::LEScanFilterPolicy::BASIC_UNFILTERED);
  EXPECT_EQ(scan.scan_interval, 0u);
  EXPECT_EQ(scan.scan_window, 0u);
  EXPECT_FALSE(scan.filter_duplicates);
  EXPECT_EQ(controller.advertising_procedure(),
            FakeController::ExtendedOperationType::kUnknown);
  EXPECT_EQ(controller.scan_procedure(),
            FakeController::ExtendedOperationType::kUnknown);

  // Extended advertising and scanning commands now succeed after reset.
  recorder.Clear();
  SendCmd(controller, MakeSetExtendedAdvParamsCommand(0).data());
  constexpr size_t kExtScanSize =
      pwemb::LESetExtendedScanParametersCommand::MinSizeInBytes() +
      pwemb::LESetExtendedScanParametersData::IntrinsicSizeInBytes();
  auto ext_scan =
      hci::CommandPacket::New<pwemb::LESetExtendedScanParametersCommandWriter>(
          hci_spec::kLESetExtendedScanParameters, kExtScanSize);
  ext_scan.view_t().own_address_type().Write(pwemb::LEOwnAddressType::PUBLIC);
  ext_scan.view_t().scanning_filter_policy().Write(
      pwemb::LEScanFilterPolicy::BASIC_UNFILTERED);
  ext_scan.view_t().scanning_phys().le_1m().Write(true);
  ext_scan.view_t().data()[0].scan_type().Write(pwemb::LEScanType::PASSIVE);
  ext_scan.view_t().data()[0].scan_interval().Write(0x0020);
  ext_scan.view_t().data()[0].scan_window().Write(0x0010);
  SendCmd(controller, ext_scan.data());
  RunUntilIdle();

  EXPECT_EQ(recorder.LastCommandCompleteStatus(
                pwemb::OpCode::LE_SET_EXTENDED_ADVERTISING_PARAMETERS_V1),
            pwemb::StatusCode::SUCCESS);
  EXPECT_EQ(recorder.LastCommandCompleteStatus(
                pwemb::OpCode::LE_SET_EXTENDED_SCAN_PARAMETERS),
            pwemb::StatusCode::SUCCESS);
}

TEST_F(FakeControllerTest, ResetCancelsPendingAdvertisingReportsTask) {
  FakeController controller(dispatcher());
  EventRecorder recorder(controller);
  controller.AddPeer(std::make_unique<FakePeer>(kLeAddr1, dispatcher()));

  SendCmd(controller,
          MakeLeScanEnableCommand(pwemb::GenericEnableParam::ENABLE,
                                  pwemb::GenericEnableParam::DISABLE)
              .data());
  SendEmptyCmd(controller, hci_spec::kReset);
  SendCmd(controller,
          MakeLeScanEnableCommand(pwemb::GenericEnableParam::ENABLE,
                                  pwemb::GenericEnableParam::ENABLE)
              .data());
  RunUntilIdle();

  EXPECT_EQ(recorder.LastCommandCompleteStatus(pwemb::OpCode::RESET),
            pwemb::StatusCode::SUCCESS);
  EXPECT_TRUE(controller.le_scan_state().enabled);
  EXPECT_TRUE(controller.le_scan_state().filter_duplicates);
  // Only the two scan-enable rounds emit reports; the pre-reset recurring task
  // was cancelled instead of firing after post-reset re-enable.
  EXPECT_EQ(recorder.CountEventCode(hci_spec::kLEMetaEventCode), 2u);
}

TEST_F(FakeControllerTest, ResetClearsExtendedAdvertisingState) {
  FakeController controller(dispatcher());
  FakeController::Settings settings;
  settings.ApplyExtendedLEConfig();
  controller.set_settings(settings);
  controller.set_num_supported_advertising_sets(1);

  EventRecorder recorder(controller);

  // Create and enable extended advertising set handle 0.
  SendCmd(controller, MakeSetExtendedAdvParamsCommand(0).data());
  constexpr size_t kScanRspSize =
      pwemb::LESetExtendedScanResponseDataCommand::MinSizeInBytes() + 2;
  auto scan_rsp = hci::CommandPacket::New<
      pwemb::LESetExtendedScanResponseDataCommandWriter>(
      hci_spec::kLESetExtendedScanResponseData, kScanRspSize);
  scan_rsp.view_t().advertising_handle().Write(0);
  scan_rsp.view_t().operation().Write(pwemb::LESetExtendedAdvDataOp::COMPLETE);
  scan_rsp.view_t().scan_response_data_length().Write(2);
  SendCmd(controller, scan_rsp.data());

  constexpr size_t kEnableSize =
      pwemb::LESetExtendedAdvertisingEnableCommand::MinSizeInBytes() +
      pwemb::LESetExtendedAdvertisingEnableData::IntrinsicSizeInBytes();
  auto adv_enable = hci::CommandPacket::New<
      pwemb::LESetExtendedAdvertisingEnableCommandWriter>(
      hci_spec::kLESetExtendedAdvertisingEnable, kEnableSize);
  adv_enable.view_t().enable().Write(pwemb::GenericEnableParam::ENABLE);
  adv_enable.view_t().num_sets().Write(1);
  adv_enable.view_t().data()[0].advertising_handle().Write(0);
  adv_enable.view_t().data()[0].duration().Write(0);
  adv_enable.view_t().data()[0].max_extended_advertising_events().Write(0);
  SendCmd(controller, adv_enable.data());
  RunUntilIdle();
  ASSERT_EQ(recorder.LastCommandCompleteStatus(
                pwemb::OpCode::LE_SET_EXTENDED_ADVERTISING_ENABLE),
            pwemb::StatusCode::SUCCESS);

  // Reset clears extended advertising sets and procedure lock-in.
  recorder.Clear();
  SendEmptyCmd(controller, hci_spec::kReset);
  RunUntilIdle();
  EXPECT_EQ(recorder.LastCommandCompleteStatus(pwemb::OpCode::RESET),
            pwemb::StatusCode::SUCCESS);
  EXPECT_EQ(controller.advertising_procedure(),
            FakeController::ExtendedOperationType::kUnknown);

  recorder.Clear();
  auto remove_set =
      hci::CommandPacket::New<pwemb::LERemoveAdvertisingSetCommandWriter>(
          hci_spec::kLERemoveAdvertisingSet);
  remove_set.view_t().advertising_handle().Write(0);
  SendCmd(controller, remove_set.data());

  auto legacy_adv =
      hci::CommandPacket::New<pwemb::LESetAdvertisingParametersCommandWriter>(
          hci_spec::kLESetAdvertisingParameters);
  legacy_adv.view_t().advertising_interval_min().Write(
      hci_spec::kLEAdvertisingIntervalMin);
  legacy_adv.view_t().advertising_interval_max().Write(
      hci_spec::kLEAdvertisingIntervalMin + 1);
  legacy_adv.view_t().adv_type().Write(
      pwemb::LEAdvertisingType::NOT_CONNECTABLE_UNDIRECTED);
  legacy_adv.view_t().own_address_type().Write(pwemb::LEOwnAddressType::PUBLIC);
  SendCmd(controller, legacy_adv.data());
  RunUntilIdle();

  EXPECT_EQ(recorder.LastCommandCompleteStatus(
                pwemb::OpCode::LE_REMOVE_ADVERTISING_SET),
            pwemb::StatusCode::UNKNOWN_ADVERTISING_IDENTIFIER);
  EXPECT_EQ(recorder.LastCommandCompleteStatus(
                pwemb::OpCode::LE_SET_ADVERTISING_PARAMETERS),
            pwemb::StatusCode::SUCCESS);
}

TEST_F(FakeControllerTest, ResetClearsVendorBatchScanState) {
  FakeController controller(dispatcher());
  FakeController::Settings settings;
  settings.ApplyAndroidVendorExtensionDefaults();
  controller.set_settings(settings);
  controller.AddPeer(std::make_unique<FakePeer>(kLeAddr1, dispatcher()));

  EventRecorder recorder(controller);

  // Enable Android vendor batch scanning and read results.
  auto batch_enable =
      hci::CommandPacket::New<android_emb::LEBatchScanEnableCommandWriter>(
          android_hci::kLEBatchScan);
  batch_enable.view_t().vendor_command().sub_opcode().Write(
      android_hci::kLEBatchScanEnableSubopcode);
  batch_enable.view_t().enabled().Write(pwemb::GenericEnableParam::ENABLE);
  SendCmd(controller, batch_enable.data());

  auto batch_params = hci::CommandPacket::New<
      android_emb::LEBatchScanSetScanParametersCommandWriter>(
      android_hci::kLEBatchScan);
  batch_params.view_t().vendor_command().sub_opcode().Write(
      android_hci::kLEBatchScanSetScanParametersSubopcode);
  batch_params.view_t().full_mode_enabled().Write(true);
  batch_params.view_t().interval().Write(0x0040);
  batch_params.view_t().window().Write(0x0020);
  batch_params.view_t().own_address_type().Write(
      android_emb::BatchScanOwnAddressType::RANDOM);
  SendCmd(controller, batch_params.data());

  auto batch_read =
      hci::CommandPacket::New<android_emb::LEBatchScanReadResultsCommandWriter>(
          android_hci::kLEBatchScan);
  batch_read.view_t().vendor_command().sub_opcode().Write(
      android_hci::kLEBatchScanReadResultParametersSubopcode);
  batch_read.view_t().read_mode().Write(android_emb::BatchScanReadMode::FULL);
  SendCmd(controller, batch_read.data());
  RunUntilIdle();
  ASSERT_TRUE(controller.le_scan_state().batch_scan_enabled);
  ASSERT_GT(controller.le_scan_state().batch_scan_num_peers_read, 0u);
  ASSERT_EQ(controller.scan_procedure(),
            FakeController::ExtendedOperationType::kVendor);

  // Reset clears batch scan state and vendor scan procedure lock-in; legacy
  // scan commands succeed afterwards.
  recorder.Clear();
  SendEmptyCmd(controller, hci_spec::kReset);
  RunUntilIdle();
  EXPECT_EQ(recorder.LastCommandCompleteStatus(pwemb::OpCode::RESET),
            pwemb::StatusCode::SUCCESS);
  EXPECT_FALSE(controller.le_scan_state().batch_scan_enabled);
  EXPECT_FALSE(controller.le_scan_state().enabled);
  EXPECT_EQ(controller.le_scan_state().batch_scan_num_peers_read, 0u);
  EXPECT_EQ(controller.scan_procedure(),
            FakeController::ExtendedOperationType::kUnknown);

  recorder.Clear();
  auto scan_params =
      hci::CommandPacket::New<pwemb::LESetScanParametersCommandWriter>(
          hci_spec::kLESetScanParameters);
  scan_params.view_t().le_scan_type().Write(pwemb::LEScanType::PASSIVE);
  scan_params.view_t().le_scan_interval().Write(0x0020);
  scan_params.view_t().le_scan_window().Write(0x0010);
  scan_params.view_t().own_address_type().Write(
      pwemb::LEOwnAddressType::PUBLIC);
  scan_params.view_t().scanning_filter_policy().Write(
      pwemb::LEScanFilterPolicy::BASIC_UNFILTERED);
  SendCmd(controller, scan_params.data());
  RunUntilIdle();
  EXPECT_EQ(
      recorder.LastCommandCompleteStatus(pwemb::OpCode::LE_SET_SCAN_PARAMETERS),
      pwemb::StatusCode::SUCCESS);
}

TEST_F(FakeControllerTest, ResetClearsPeriodicAdvertisingState) {
  FakeController controller(dispatcher());
  EventRecorder recorder(controller);

  auto peer1 = std::make_unique<FakePeer>(kLeAddr1, dispatcher());
  peer1->AddPeriodicAdvertisement(/*advertising_sid=*/1,
                                  DynamicByteBuffer(StaticByteBuffer(0x01)));
  controller.AddPeer(std::move(peer1));
  controller.AddPeer(std::make_unique<FakePeer>(kLeAddr2, dispatcher()));

  auto enable_ext_scan = [&]() {
    SendCmd(controller,
            MakeLeExtendedScanEnableCommand(
                pwemb::GenericEnableParam::ENABLE,
                pwemb::LEExtendedDuplicateFilteringOption::ENABLED)
                .data());
  };

  // Establish a sync for peer1 and leave a second create-sync pending.
  SendCmd(controller, LEAddDeviceToPeriodicAdvertiserListPacket(kLeAddr1, 1));
  enable_ext_scan();
  SendCmd(controller,
          LEPeriodicAdvertisingCreateSyncPacket(
              kLeAddr1,
              1,
              10,
              /*filter_duplicates=*/true,
              /*use_periodic_advertiser_list=*/true));
  RunUntilIdle();
  ASSERT_EQ(controller.periodic_advertising_syncs().size(), 1u);

  SendCmd(controller, LEAddDeviceToPeriodicAdvertiserListPacket(kLeAddr2, 2));
  SendCmd(controller,
          LEPeriodicAdvertisingCreateSyncPacket(
              kLeAddr2,
              2,
              10,
              /*filter_duplicates=*/true,
              /*use_periodic_advertiser_list=*/true));
  RunUntilIdle();
  ASSERT_EQ(recorder.LastCommandStatus(
                pwemb::OpCode::LE_PERIODIC_ADVERTISING_CREATE_SYNC),
            pwemb::StatusCode::SUCCESS);

  recorder.Clear();
  SendEmptyCmd(controller, hci_spec::kReset);
  RunUntilIdle();
  EXPECT_EQ(recorder.LastCommandCompleteStatus(pwemb::OpCode::RESET),
            pwemb::StatusCode::SUCCESS);
  EXPECT_TRUE(controller.periodic_advertising_syncs().empty());

  // Pending sync, advertiser list, and sync handles are all cleared.
  recorder.Clear();
  SendCmd(controller, LEPeriodicAdvertisingCreateSyncCancelPacket());
  SendCmd(controller,
          LERemoveDeviceFromPeriodicAdvertiserListPacket(kLeAddr1, 1));
  SendCmd(controller, LEPeriodicAdvertisingTerminateSyncPacket(1));
  RunUntilIdle();

  EXPECT_EQ(recorder.LastCommandCompleteStatus(
                pwemb::OpCode::LE_PERIODIC_ADVERTISING_CREATE_SYNC_CANCEL),
            pwemb::StatusCode::COMMAND_DISALLOWED);
  EXPECT_EQ(recorder.LastCommandCompleteStatus(
                pwemb::OpCode::LE_REMOVE_DEVICE_FROM_PERIODIC_ADVERTISER_LIST),
            pwemb::StatusCode::UNKNOWN_ADVERTISING_IDENTIFIER);
  EXPECT_EQ(recorder.LastCommandCompleteStatus(
                pwemb::OpCode::LE_PERIODIC_ADVERTISING_TERMINATE_SYNC),
            pwemb::StatusCode::UNKNOWN_ADVERTISING_IDENTIFIER);

  // Re-establishing a sync after reset allocates sync_handle 1 again.
  recorder.Clear();
  SendCmd(controller, LEAddDeviceToPeriodicAdvertiserListPacket(kLeAddr1, 1));
  enable_ext_scan();
  SendCmd(controller,
          LEPeriodicAdvertisingCreateSyncPacket(
              kLeAddr1,
              1,
              10,
              /*filter_duplicates=*/true,
              /*use_periodic_advertiser_list=*/true));
  RunUntilIdle();

  std::optional<uint16_t> new_sync_handle;
  for (const auto& evt : recorder.events()) {
    if (pwemb::MakeEventHeaderView(evt.data(), evt.size())
            .event_code_uint()
            .Read() != hci_spec::kLEMetaEventCode) {
      continue;
    }
    if (pwemb::MakeLEMetaEventView(evt.data(), evt.size())
            .subevent_code_enum()
            .Read() ==
        pwemb::LeSubEventCode::PERIODIC_ADVERTISING_SYNC_ESTABLISHED_V2) {
      new_sync_handle =
          pwemb::MakeLEPeriodicAdvertisingSyncEstablishedSubeventV2View(
              evt.data(), evt.size())
              .sync_handle()
              .Read();
    }
  }
  EXPECT_EQ(new_sync_handle, 1u);
}

TEST_F(FakeControllerTest,
       ResetDisconnectsPeersSilentlyAndCancelsPendingLeConnection) {
  FakeController controller(dispatcher());
  FakeController::Settings settings;
  settings.le_connection_delay = std::chrono::seconds(5);
  controller.set_settings(settings);

  EventRecorder recorder(controller);
  int conn_state_cb_count = 0;
  controller.set_connection_state_callback(
      [&](const DeviceAddress&, hci_spec::ConnectionHandle, bool, bool) {
        ++conn_state_cb_count;
      });

  controller.AddPeer(std::make_unique<FakePeer>(kLeAddr1, dispatcher()));
  controller.AddPeer(std::make_unique<FakePeer>(kLeAddr2, dispatcher()));

  controller.ConnectLowEnergy(kLeAddr1);
  RunUntilIdle();
  FakePeer* peer1 = controller.FindPeer(kLeAddr1);
  FakePeer* peer2 = controller.FindPeer(kLeAddr2);
  ASSERT_NE(peer1, nullptr);
  ASSERT_NE(peer2, nullptr);
  ASSERT_TRUE(peer1->connected());
  const int conn_cb_before_reset = conn_state_cb_count;

  SendCmd(controller, MakeLeCreateConnectionCommand(kLeAddr2).data());
  RunUntilIdle();
  ASSERT_TRUE(controller.le_connect_params().has_value());

  // Send HCI_Reset and advance past the delayed LE connection completion.
  recorder.Clear();
  SendEmptyCmd(controller, hci_spec::kReset);
  RunFor(std::chrono::seconds(10));

  EXPECT_EQ(recorder.events().size(), 1u);
  EXPECT_EQ(recorder.LastCommandCompleteStatus(pwemb::OpCode::RESET),
            pwemb::StatusCode::SUCCESS);
  EXPECT_FALSE(
      recorder.HasEventCode(hci_spec::kDisconnectionCompleteEventCode));
  EXPECT_FALSE(recorder.HasEventCode(hci_spec::kLEMetaEventCode));
  EXPECT_EQ(conn_state_cb_count, conn_cb_before_reset);

  // Peers remain registered in the RF environment, but are disconnected.
  EXPECT_EQ(controller.FindPeer(kLeAddr1), peer1);
  EXPECT_EQ(controller.FindPeer(kLeAddr2), peer2);
  EXPECT_FALSE(peer1->connected());
  EXPECT_TRUE(peer1->logical_links().empty());
  EXPECT_FALSE(peer2->connected());
  EXPECT_FALSE(controller.le_connect_params().has_value());

  recorder.Clear();
  SendEmptyCmd(controller, hci_spec::kLECreateConnectionCancel);
  RunUntilIdle();
  EXPECT_EQ(recorder.LastCommandCompleteStatus(
                pwemb::OpCode::LE_CREATE_CONNECTION_CANCEL),
            pwemb::StatusCode::COMMAND_DISALLOWED);

  recorder.Clear();
  SendCmd(controller, MakeLeCreateConnectionCommand(kLeAddr1).data());
  RunFor(std::chrono::seconds(10));
  EXPECT_EQ(recorder.LastCommandStatus(pwemb::OpCode::LE_CREATE_CONNECTION),
            pwemb::StatusCode::SUCCESS);
  EXPECT_TRUE(peer1->connected());
  EXPECT_TRUE(peer1->HasLink(1));
}

TEST_F(FakeControllerTest,
       ResetCancelsPendingBrEdrConnectionAndClearsIncomingRequest) {
  FakeController controller(dispatcher());
  EventRecorder recorder(controller);

  controller.AddPeer(std::make_unique<FakePeer>(
      kBrEdrAddr1, dispatcher(), /*connectable=*/false));
  controller.AddPeer(std::make_unique<FakePeer>(
      kBrEdrAddr2, dispatcher(), /*connectable=*/true));

  SendCmd(controller, CreateConnectionPacket(kBrEdrAddr1));
  controller.SendConnectionRequest(kBrEdrAddr2, pwemb::LinkType::ESCO);
  RunUntilIdle();
  ASSERT_EQ(recorder.LastCommandStatus(pwemb::OpCode::CREATE_CONNECTION),
            pwemb::StatusCode::SUCCESS);

  // Send HCI_Reset and advance past the 5.12s BR/EDR page timeout.
  recorder.Clear();
  SendEmptyCmd(controller, hci_spec::kReset);
  RunFor(std::chrono::seconds(10));

  EXPECT_EQ(recorder.events().size(), 1u);
  EXPECT_EQ(recorder.LastCommandCompleteStatus(pwemb::OpCode::RESET),
            pwemb::StatusCode::SUCCESS);
  EXPECT_FALSE(recorder.HasEventCode(hci_spec::kConnectionCompleteEventCode));

  // Cancel reports no pending connection, incoming request is cleared, and a
  // new BR/EDR connection succeeds.
  recorder.Clear();
  SendCmd(controller, CreateConnectionCancelPacket(kBrEdrAddr1));
  auto accept_sco = hci::CommandPacket::New<
      pwemb::EnhancedAcceptSynchronousConnectionRequestCommandWriter>(
      hci_spec::kEnhancedAcceptSynchronousConnectionRequest);
  accept_sco.view_t().bd_addr().CopyFrom(kBrEdrAddr2.value().view());
  SendCmd(controller, accept_sco.data());
  RunUntilIdle();

  EXPECT_EQ(recorder.LastCommandCompleteStatus(
                pwemb::OpCode::CREATE_CONNECTION_CANCEL),
            pwemb::StatusCode::UNKNOWN_CONNECTION_ID);
  EXPECT_EQ(recorder.LastCommandStatus(
                pwemb::OpCode::ENHANCED_ACCEPT_SYNCHRONOUS_CONNECTION_REQUEST),
            pwemb::StatusCode::UNKNOWN_CONNECTION_ID);

  recorder.Clear();
  SendCmd(controller, CreateConnectionPacket(kBrEdrAddr2));
  RunUntilIdle();
  EXPECT_EQ(recorder.LastCommandStatus(pwemb::OpCode::CREATE_CONNECTION),
            pwemb::StatusCode::SUCCESS);
  EXPECT_TRUE(controller.FindPeer(kBrEdrAddr2)->connected());
}

TEST_F(FakeControllerTest, ResetClearsApcfFilterState) {
  FakeController controller(dispatcher());
  FakeController::Settings settings;
  settings.max_apcf_filters = 10;
  settings.ApplyAndroidVendorExtensionDefaults();
  controller.set_settings(settings);
  EventRecorder recorder(controller);

  auto apcf_enable =
      hci::CommandPacket::New<android_emb::LEApcfEnableCommandWriter>(
          android_hci::kLEApcf);
  apcf_enable.view_t().vendor_command().sub_opcode().Write(
      android_hci::kLEApcfEnableSubopcode);
  apcf_enable.view_t().enabled().Write(pwemb::GenericEnableParam::ENABLE);
  SendCmd(controller, apcf_enable.data());
  SendAddFilterCommand(
      controller, android_emb::ApcfSubOpcode::SET_FILTERING_PARAMETERS, 1);
  SendAddFilterCommand(controller, android_emb::ApcfSubOpcode::LOCAL_NAME, 1);
  RunUntilIdle();

  ASSERT_TRUE(controller.packet_filter_state().enabled);
  ASSERT_EQ(controller.packet_filter_state().available_filters(), 9u);

  recorder.Clear();
  SendEmptyCmd(controller, hci_spec::kReset);
  RunUntilIdle();
  EXPECT_EQ(recorder.LastCommandCompleteStatus(pwemb::OpCode::RESET),
            pwemb::StatusCode::SUCCESS);

  // APCF runtime state cleared while hardware max_filters is preserved.
  EXPECT_FALSE(controller.packet_filter_state().enabled);
  EXPECT_TRUE(controller.packet_filter_state().filters.empty());
  EXPECT_TRUE(controller.packet_filter_state().filters_local_name.empty());
  EXPECT_EQ(controller.packet_filter_state().max_filters, 10u);
  EXPECT_EQ(controller.packet_filter_state().available_filters(), 10u);
}

TEST_F(FakeControllerTest, ResetClearsA2dpOffloadState) {
  FakeController controller(dispatcher());
  EventRecorder recorder(controller);

  l2cap::A2dpOffloadManager::Configuration config{};
  config.codec = android_emb::A2dpCodecType::SBC;
  config.max_latency = 10;
  config.scms_t_enable.SetToZeros();
  config.scms_t_enable.view().enabled().Write(
      pwemb::GenericEnableParam::DISABLE);
  config.sampling_frequency = android_emb::A2dpSamplingFrequency::HZ_44100;
  config.bits_per_sample = android_emb::A2dpBitsPerSample::BITS_PER_SAMPLE_16;
  config.channel_mode = android_emb::A2dpChannelMode::STEREO;
  config.encoded_audio_bit_rate = 328000;
  config.sbc_configuration.SetToZeros();

  constexpr hci_spec::ConnectionHandle kConnectionHandle = 1;
  constexpr l2cap::ChannelId kL2capChannelId = 0x0040;
  constexpr uint16_t kL2capMtuSize = 672;

  SendCmd(controller,
          StartA2dpOffloadRequest(
              config, kConnectionHandle, kL2capChannelId, kL2capMtuSize));
  RunUntilIdle();
  ASSERT_EQ(recorder.LastCommandCompleteStatus(
                pwemb::OpCode::ANDROID_A2DP_HARDWARE_OFFLOAD),
            pwemb::StatusCode::SUCCESS);

  recorder.Clear();
  SendEmptyCmd(controller, hci_spec::kReset);
  RunUntilIdle();
  EXPECT_EQ(recorder.LastCommandCompleteStatus(pwemb::OpCode::RESET),
            pwemb::StatusCode::SUCCESS);

  // A2DP offload state cleared: Stop fails and Start succeeds again.
  recorder.Clear();
  SendCmd(controller, StopA2dpOffloadRequest());
  RunUntilIdle();
  EXPECT_EQ(recorder.LastCommandCompleteStatus(
                pwemb::OpCode::ANDROID_A2DP_HARDWARE_OFFLOAD),
            pwemb::StatusCode::REPEATED_ATTEMPTS);

  recorder.Clear();
  SendCmd(controller,
          StartA2dpOffloadRequest(
              config, kConnectionHandle, kL2capChannelId, kL2capMtuSize));
  RunUntilIdle();
  EXPECT_EQ(recorder.LastCommandCompleteStatus(
                pwemb::OpCode::ANDROID_A2DP_HARDWARE_OFFLOAD),
            pwemb::StatusCode::SUCCESS);
}

TEST_F(FakeControllerTest,
       ResetRevertsEventMasksAndHostFeaturesWhilePreservingSettingsAndHooks) {
  FakeController controller(dispatcher());
  FakeController::Settings settings;
  // ApplyDualModeDefaults() sets kSecureSimplePairingHostSupport on
  // lmp_features_page1; keep that non-zero baseline to verify reset restores
  // pre-init settings while clearing runtime host feature writes.
  settings.ApplyDualModeDefaults();
  constexpr uint64_t kBaselinePage1 = static_cast<uint64_t>(
      hci_spec::LMPFeature::kSecureSimplePairingHostSupport);
  ASSERT_EQ(settings.lmp_features_page1, kBaselinePage1);
  settings.le_features = static_cast<uint64_t>(
      hci_spec::LESupportedFeature::kLEExtendedAdvertising);
  settings.bd_addr = kBrEdrAddr1;
  settings.acl_data_packet_length = 256;
  settings.le_acl_data_packet_length = 128;
  settings.SupportedCommandsView()
      .le_read_maximum_advertising_data_length()
      .Write(true);
  controller.set_settings(settings);
  controller.set_num_supported_advertising_sets(4);
  controller.set_maximum_advertising_data_length(1000);

  controller.SetDefaultResponseStatus(hci_spec::kWriteExtendedInquiryResponse,
                                      pwemb::StatusCode::HARDWARE_FAILURE);
  bool pause_hook_called = false;
  controller.pause_responses_for_opcode(hci_spec::kReadLocalVersionInfo,
                                        [&](fit::closure resume) {
                                          pause_hook_called = true;
                                          resume();
                                        });

  EventRecorder recorder(controller);

  // Mutate event masks and host-controlled feature bits.
  auto set_mask = hci::CommandPacket::New<pwemb::SetEventMaskCommandWriter>(
      hci_spec::kSetEventMask);
  set_mask.view_t().event_mask().Write(0x123456789ABCDEF0ull);
  SendCmd(controller, set_mask.data());

  auto set_le_mask =
      hci::CommandPacket::New<pwemb::LESetEventMaskCommandWriter>(
          hci_spec::kLESetEventMask);
  constexpr uint64_t kTestLeEventMask =
      static_cast<uint64_t>(hci_spec::LEEventMask::kLEConnectionComplete) |
      static_cast<uint64_t>(hci_spec::LEEventMask::kLEAdvertisingReport);
  set_le_mask.view_t().le_event_mask().BackingStorage().WriteUInt(
      kTestLeEventMask);
  SendCmd(controller, set_le_mask.data());

  auto write_le_host =
      hci::CommandPacket::New<pwemb::WriteLEHostSupportCommandWriter>(
          hci_spec::kWriteLEHostSupport);
  write_le_host.view_t().le_supported_host().Write(
      pwemb::GenericEnableParam::ENABLE);
  SendCmd(controller, write_le_host.data());

  auto write_sc_host = hci::CommandPacket::New<
      pwemb::WriteSecureConnectionsHostSupportCommandWriter>(
      hci_spec::kWriteSecureConnectionsHostSupport);
  write_sc_host.view_t().secure_connections_host_support().Write(
      pwemb::GenericEnableParam::ENABLE);
  SendCmd(controller, write_sc_host.data());

  auto set_host_feat =
      hci::CommandPacket::New<pwemb::LESetHostFeatureCommandWriter>(
          hci_spec::kLESetHostFeature);
  set_host_feat.view_t().bit_number().Write(
      static_cast<uint8_t>(hci_spec::LESupportedFeatureBitPos::
                               kConnectedIsochronousStreamHostSupport));
  set_host_feat.view_t().bit_value().Write(pwemb::GenericEnableParam::ENABLE);
  SendCmd(controller, set_host_feat.data());
  RunUntilIdle();

  ASSERT_EQ(controller.settings().event_mask, 0x123456789ABCDEF0ull);
  ASSERT_EQ(controller.settings().le_event_mask, kTestLeEventMask);
  ASSERT_EQ(controller.settings().lmp_features_page1,
            kBaselinePage1 |
                static_cast<uint64_t>(hci_spec::LMPFeature::kLESupportedHost) |
                static_cast<uint64_t>(
                    hci_spec::LMPFeature::kSecureConnectionsHostSupport));
  ASSERT_NE(
      controller.le_features() &
          static_cast<uint64_t>(hci_spec::LESupportedFeature::
                                    kConnectedIsochronousStreamHostSupport),
      0u);

  recorder.Clear();
  SendEmptyCmd(controller, hci_spec::kReset);
  RunUntilIdle();
  EXPECT_EQ(recorder.LastCommandCompleteStatus(pwemb::OpCode::RESET),
            pwemb::StatusCode::SUCCESS);

  // Event masks and runtime host-written features reverted; pre-init
  // baseline features preserved.
  EXPECT_EQ(controller.settings().event_mask, 0u);
  EXPECT_EQ(controller.settings().le_event_mask, 0u);
  EXPECT_EQ(controller.settings().lmp_features_page1, kBaselinePage1);
  EXPECT_EQ(controller.le_features(),
            static_cast<uint64_t>(
                hci_spec::LESupportedFeature::kLEExtendedAdvertising));

  // Verify hardware settings and test hooks survived reset.
  recorder.Clear();
  SendEmptyCmd(controller, hci_spec::kReadBDADDR);
  SendEmptyCmd(controller, hci_spec::kReadBufferSize);
  SendEmptyCmd(controller, hci_spec::kLEReadBufferSizeV1);
  SendEmptyCmd(controller, hci_spec::kReadSimplePairingMode);
  SendEmptyCmd(controller, hci_spec::kLEReadNumSupportedAdvertisingSets);
  SendEmptyCmd(controller, hci_spec::kLEReadMaximumAdvertisingDataLength);
  SendCmd(
      controller,
      hci::CommandPacket::New<pwemb::WriteExtendedInquiryResponseCommandWriter>(
          hci_spec::kWriteExtendedInquiryResponse)
          .data());
  SendEmptyCmd(controller, hci_spec::kReadLocalVersionInfo);
  RunUntilIdle();

  auto bd_addr =
      recorder
          .LastCommandCompleteView<pwemb::ReadBdAddrCommandCompleteEventView>(
              pwemb::OpCode::READ_BD_ADDR);
  ASSERT_TRUE(bd_addr.has_value());
  EXPECT_EQ(DeviceAddressBytes(bd_addr->bd_addr()), kBrEdrAddr1.value());

  auto buf = recorder.LastCommandCompleteView<
      pwemb::ReadBufferSizeCommandCompleteEventView>(
      pwemb::OpCode::READ_BUFFER_SIZE);
  ASSERT_TRUE(buf.has_value());
  EXPECT_EQ(buf->acl_data_packet_length().Read(), 256u);

  auto le_buf = recorder.LastCommandCompleteView<
      pwemb::LEReadBufferSizeV1CommandCompleteEventView>(
      pwemb::OpCode::LE_READ_BUFFER_SIZE_V1);
  ASSERT_TRUE(le_buf.has_value());
  EXPECT_EQ(le_buf->le_acl_data_packet_length().Read(), 128u);

  auto ssp = recorder.LastCommandCompleteView<
      pwemb::ReadSimplePairingModeCommandCompleteEventView>(
      pwemb::OpCode::READ_SIMPLE_PAIRING_MODE);
  ASSERT_TRUE(ssp.has_value());
  EXPECT_EQ(ssp->simple_pairing_mode().Read(),
            pwemb::GenericEnableParam::ENABLE);

  auto num_sets = recorder.LastCommandCompleteView<
      pwemb::LEReadNumberOfSupportedAdvertisingSetsCommandCompleteEventView>(
      pwemb::OpCode::LE_READ_NUMBER_OF_SUPPORTED_ADVERTISING_SETS);
  ASSERT_TRUE(num_sets.has_value());
  EXPECT_EQ(num_sets->num_supported_advertising_sets().Read(), 4u);

  auto max_len = recorder.LastCommandCompleteView<
      pwemb::LEReadMaximumAdvertisingDataLengthCommandCompleteEventView>(
      pwemb::OpCode::LE_READ_MAXIMUM_ADVERTISING_DATA_LENGTH);
  ASSERT_TRUE(max_len.has_value());
  EXPECT_EQ(max_len->max_advertising_data_length().Read(), 1000u);

  EXPECT_EQ(recorder.LastCommandCompleteStatus(
                pwemb::OpCode::WRITE_EXTENDED_INQUIRY_RESPONSE),
            pwemb::StatusCode::HARDWARE_FAILURE);
  EXPECT_TRUE(pause_hook_called);
}

}  // namespace bt::testing
