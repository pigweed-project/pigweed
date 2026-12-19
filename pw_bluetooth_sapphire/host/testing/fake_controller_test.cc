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
#include <memory>
#include <optional>
#include <vector>

#include "pw_bluetooth_sapphire/internal/host/common/byte_buffer.h"
#include "pw_bluetooth_sapphire/internal/host/common/device_address.h"
#include "pw_bluetooth_sapphire/internal/host/hci-spec/protocol.h"
#include "pw_bluetooth_sapphire/internal/host/hci-spec/vendor_protocol.h"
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
  controller.SetEventFunction(
      [&event_cb_count](pw::span<const std::byte> packet_bytes) {
        auto header_view = pw::bluetooth::emboss::MakeEventHeaderView(
            reinterpret_cast<const uint8_t*>(packet_bytes.data()),
            packet_bytes.size());

        if (header_view.event_code_uint().Read() ==
            hci_spec::kCommandStatusEventCode) {
          auto command_status_view =
              pw::bluetooth::emboss::MakeCommandStatusEventView(
                  reinterpret_cast<const uint8_t*>(packet_bytes.data()),
                  packet_bytes.size());
          EXPECT_EQ(command_status_view.status().Read(),
                    pw::bluetooth::emboss::StatusCode::SUCCESS);
          ++event_cb_count;
        } else if (header_view.event_code_uint().Read() ==
                   hci_spec::kInquiryCompleteEventCode) {
          auto inquiry_complete_view =
              pw::bluetooth::emboss::MakeInquiryCompleteEventView(
                  reinterpret_cast<const uint8_t*>(packet_bytes.data()),
                  packet_bytes.size());
          EXPECT_EQ(inquiry_complete_view.status().Read(),
                    pw::bluetooth::emboss::StatusCode::SUCCESS);
          ++event_cb_count;
        }

        else {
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

}  // namespace bt::testing
