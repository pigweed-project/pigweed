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

#include "pw_bluetooth_proxy/internal/l2cap_signaling_channel.h"

#include <mutex>
#include <optional>

#include "pw_assert/check.h"
#include "pw_bluetooth/emboss_util.h"
#include "pw_bluetooth/l2cap_frames.emb.h"
#include "pw_bluetooth_proxy/direction.h"
#include "pw_bluetooth_proxy/internal/l2cap_channel_manager.h"
#include "pw_bluetooth_proxy/internal/locked_l2cap_channel.h"
#include "pw_bluetooth_proxy/l2cap_channel_common.h"
#include "pw_bytes/span.h"
#include "pw_log/log.h"
#include "pw_multibuf/multibuf.h"
#include "pw_span/cast.h"
#include "pw_status/status.h"

namespace pw::bluetooth::proxy {

L2capSignalingChannel::L2capSignalingChannel(
    L2capChannelManager& l2cap_channel_manager)
    : l2cap_channel_manager_(l2cap_channel_manager) {}

Status L2capSignalingChannel::Init(uint16_t connection_handle,
                                   AclTransportType transport) {
  PW_TRY_ASSIGN(
      channel_,
      l2cap_channel_manager_.CreateSignalingChannel(
          connection_handle,
          transport,
          pw::bind_member<&L2capSignalingChannel::HandlePayloadFromController>(
              this),
          pw::bind_member<&L2capSignalingChannel::HandlePayloadFromHost>(
              this)));
  return OkStatus();
}

bool L2capSignalingChannel::OnCFramePayload(
    Direction direction, pw::span<const uint8_t> cframe_payload) {
  std::optional<bool> any_commands_consumed;

  do {
    auto cmd = emboss::MakeL2capSignalingCommandView(cframe_payload.data(),
                                                     cframe_payload.size());
    if (!cmd.Ok()) {
      PW_LOG_WARN(
          "Remaining buffer is too small for L2CAP command. So will forward "
          "without processing.");

      // TODO: https://pwbug.dev/379172336 - Handle partially consumed
      // signaling command packets.
      if (any_commands_consumed.value_or(false)) {
        PW_LOG_ERROR("Forwarding partially consumed C-frame");
      }
      return false;
    }

    bool current_command_consumed = HandleL2capSignalingCommand(direction, cmd);

    // TODO: https://pwbug.dev/379172336 - Handle partially consumed signaling
    // command packets.
    if (any_commands_consumed.has_value() &&
        *any_commands_consumed != current_command_consumed) {
      PW_LOG_ERROR(
          "Wasn't able to consume all commands, but don't yet support "
          "passing on some of them");
    }

    any_commands_consumed = current_command_consumed;

    cframe_payload = cframe_payload.subspan(cmd.SizeInBytes());

    // LE C-frames contain one signaling packet, while BR/EDR C-frames can
    // contain multiple.
  } while (channel_->transport() == AclTransportType::kBrEdr &&
           !cframe_payload.empty());

  if (!cframe_payload.empty()) {
    PW_LOG_WARN("Received C-frame with extra bytes, forwarding to host");

    // TODO: https://pwbug.dev/379172336 - Handle partially consumed signaling
    // command packets.
    if (any_commands_consumed.value_or(false)) {
      PW_LOG_ERROR("Forwarding partially consumed C-frame");
    }
    return false;
  }

  PW_CHECK(any_commands_consumed.has_value());
  return any_commands_consumed.value();
}

bool L2capSignalingChannel::HandlePayloadFromController(
    pw::span<uint8_t> payload) {
  // TODO: https://pwbug.dev/360929142 - "If a device receives a C-frame that
  // exceeds its L2CAP_SIG_MTU_SIZE then it shall send an
  // L2CAP_COMMAND_REJECT_RSP packet containing the supported
  // L2CAP_SIG_MTU_SIZE." We should consider taking the signaling MTU in the
  // ProxyHost constructor.
  return OnCFramePayload(Direction::kFromController, payload);
}

bool L2capSignalingChannel::HandlePayloadFromHost(pw::span<uint8_t> payload) {
  return OnCFramePayload(Direction::kFromHost, payload);
}

bool L2capSignalingChannel::HandleL2capSignalingCommand(
    Direction direction, emboss::L2capSignalingCommandView cmd) {
  PW_MODIFY_DIAGNOSTICS_PUSH();
  PW_MODIFY_DIAGNOSTIC(ignored, "-Wswitch-enum");
  switch (cmd.command_header().code().Read()) {
    case emboss::L2capSignalingPacketCode::CONNECTION_REQ: {
      Result<emboss::L2capConnectionReqView> connection_req_cmd =
          MakeEmbossView<emboss::L2capConnectionReqView>(
              cmd.BackingStorage().data(), cmd.SizeInBytes());
      if (!connection_req_cmd.ok()) {
        return false;
      }
      HandleConnectionReq(direction, *connection_req_cmd);
      return false;
    }
    case emboss::L2capSignalingPacketCode::CONNECTION_RSP: {
      Result<emboss::L2capConnectionRspView> connection_rsp_cmd =
          MakeEmbossView<emboss::L2capConnectionRspView>(
              cmd.BackingStorage().data(), cmd.SizeInBytes());
      if (!connection_rsp_cmd.ok()) {
        return false;
      }
      HandleConnectionRsp(direction, *connection_rsp_cmd);
      return false;
    }
    case emboss::L2capSignalingPacketCode::CONFIGURATION_REQ: {
      Result<emboss::L2capConfigureReqView> configure_req_cmd =
          MakeEmbossView<emboss::L2capConfigureReqView>(
              static_cast<uint32_t>(cmd.SizeInBytes()),
              cmd.BackingStorage().data(),
              cmd.SizeInBytes());
      if (!configure_req_cmd.ok()) {
        return false;
      }
      HandleConfigurationReq(direction, *configure_req_cmd);
      return false;
    }
    case emboss::L2capSignalingPacketCode::CONFIGURATION_RSP: {
      Result<emboss::L2capConfigureRspView> configure_rsp_cmd =
          MakeEmbossView<emboss::L2capConfigureRspView>(
              static_cast<uint32_t>(cmd.SizeInBytes()),
              cmd.BackingStorage().data(),
              cmd.SizeInBytes());
      if (!configure_rsp_cmd.ok()) {
        return false;
      }
      HandleConfigurationRsp(direction, *configure_rsp_cmd);
      return false;
    }
    case emboss::L2capSignalingPacketCode::DISCONNECTION_REQ: {
      Result<emboss::L2capDisconnectionReqView> disconnection_req_cmd =
          MakeEmbossView<emboss::L2capDisconnectionReqView>(
              cmd.BackingStorage().data(), cmd.SizeInBytes());
      if (!disconnection_req_cmd.ok()) {
        return false;
      }
      HandleDisconnectionReq(direction, *disconnection_req_cmd);
      return false;
    }
    case emboss::L2capSignalingPacketCode::DISCONNECTION_RSP: {
      Result<emboss::L2capDisconnectionRspView> disconnection_rsp_cmd =
          MakeEmbossView<emboss::L2capDisconnectionRspView>(
              cmd.BackingStorage().data(), cmd.SizeInBytes());
      if (!disconnection_rsp_cmd.ok()) {
        return false;
      }
      HandleDisconnectionRsp(direction, *disconnection_rsp_cmd);
      return false;
    }
    case emboss::L2capSignalingPacketCode::FLOW_CONTROL_CREDIT_IND: {
      return HandleFlowControlCreditInd(
          emboss::MakeL2capFlowControlCreditIndView(cmd.BackingStorage().data(),
                                                    cmd.SizeInBytes()));
    }
    default: {
      return false;
    }
  }
  PW_MODIFY_DIAGNOSTICS_POP();
}

void L2capSignalingChannel::HandleConnectionReq(
    Direction direction, emboss::L2capConnectionReqView cmd) {
  std::lock_guard lock(mutex_);
  if (pending_connections_.full()) {
    PW_LOG_ERROR("Reached max number of tracked pending l2cap connections.");
    return;
  }
  pending_connections_.push_back({.direction = direction,
                                  .source_cid = cmd.source_cid().Read(),
                                  .psm = cmd.psm().Read()});
}

void L2capSignalingChannel::HandleConnectionRsp(
    Direction direction, emboss::L2capConnectionRspView cmd) {
  std::lock_guard lock(mutex_);
  // Match this response to an existing pending connection request. Flip the
  // response's direction since we will be looking for a match with the
  // request's direction
  Direction request_direction = direction == Direction::kFromHost
                                    ? Direction::kFromController
                                    : Direction::kFromHost;

  struct {
    Direction direction;
    uint16_t source_cid;
  } match_info = {.direction = request_direction,
                  .source_cid = cmd.source_cid().Read()};

  auto match = [&match_info](const PendingConnection& pending) {
    // TODO: https://pwbug.dev/379558046 - Consider using identifier instead to
    // match request to response
    return pending.source_cid == match_info.source_cid &&
           pending.direction == match_info.direction;
  };
  auto pending_it = std::find_if(
      pending_connections_.begin(), pending_connections_.end(), match);
  if (pending_it == pending_connections_.end()) {
    PW_LOG_WARN("No match found for l2cap connection");
    return;
  }

  switch (cmd.result().Read()) {
    case emboss::L2capConnectionRspResultCode::SUCCESSFUL: {
      uint16_t local = direction == Direction::kFromHost
                           ? cmd.destination_cid().Read()
                           : cmd.source_cid().Read();
      uint16_t remote = direction == Direction::kFromHost
                            ? cmd.source_cid().Read()
                            : cmd.destination_cid().Read();
      // We now have complete connection info
      l2cap_channel_manager_.HandleConnectionComplete(
          L2capChannelConnectionInfo{
              .direction = request_direction,
              .psm = pending_it->psm,
              .connection_handle = channel_->connection_handle(),
              .remote_cid = remote,
              .local_cid = local,
          });
      pending_connections_.erase(pending_it);

      break;
    }
    case emboss::L2capConnectionRspResultCode::PENDING: {
      // Leave pending if result is pending.
      break;
    }
    case emboss::L2capConnectionRspResultCode::PSM_NOT_SUPPORTED:
    case emboss::L2capConnectionRspResultCode::SECURITY_BLOCK:
    case emboss::L2capConnectionRspResultCode::NO_RESOURCES_AVAILABLE:
    case emboss::L2capConnectionRspResultCode::INVALID_SOURCE_CID:
    case emboss::L2capConnectionRspResultCode::SOURCE_CID_ALREADY_ALLOCATED:
    default: {
      // All other codes mean the connection has failed.
      pending_connections_.erase(pending_it);
      break;
    }
  }
}

// TODO(b/404878244): Implement Continuation flag logic
void L2capSignalingChannel::HandleConfigurationReq(
    Direction direction, emboss::L2capConfigureReqView cmd) {
  std::lock_guard lock(mutex_);
  if (pending_configurations_.full()) {
    PW_LOG_ERROR("Reached max number of tracked pending l2cap configurations.");
    return;
  }

  std::optional<MtuOption> mtu = std::nullopt;

  size_t bytes_consumed = 0;
  size_t options_size = static_cast<size_t>(cmd.options_size().Read());
  pw::ConstByteSpan options_payload = pw::as_bytes(
      pw::span(cmd.options().BackingStorage().data(), options_size));
  while (bytes_consumed < options_size) {
    pw::ConstByteSpan remaining_bytes =
        options_payload.subspan(bytes_consumed, options_size - bytes_consumed);
    Result<emboss::L2capConfigurationOptionHeaderView> option_header =
        MakeEmbossView<emboss::L2capConfigurationOptionHeaderView>(
            remaining_bytes);
    if (!option_header.ok()) {
      return;
    }
    bytes_consumed +=
        emboss::L2capConfigurationOptionHeader::IntrinsicSizeInBytes() +
        option_header->option_length().Read();
    if (bytes_consumed > options_size) {
      return;
    }

    switch (option_header->option_type().Read()) {
      case emboss::L2capConfigurationOptionType::MTU: {
        Result<emboss::L2capMtuConfigurationOptionView> l2cap_option_view =
            MakeEmbossView<emboss::L2capMtuConfigurationOptionView>(
                remaining_bytes);
        constexpr size_t mtu_length =
            emboss::L2capMtuConfigurationOption::IntrinsicSizeInBytes() -
            emboss::L2capConfigurationOptionHeader::IntrinsicSizeInBytes();
        if (!l2cap_option_view.ok() ||
            l2cap_option_view->header().option_length().Read() != mtu_length) {
          PW_LOG_WARN(
              "HandleConfigurationReq: connection_handle=%d "
              "destination_cid=%#x identifier=%d L2capMtuConfigurationOption "
              "is "
              "malformed, dropping the configuration options.",
              channel_->connection_handle(),
              cmd.destination_cid().Read(),
              cmd.command_header().identifier().Read());
          return;
        }
        mtu.emplace(MtuOption{.mtu = l2cap_option_view->mtu().Read()});
        break;
      }
    }
  }
  uint16_t cid = cmd.destination_cid().Read();

  pending_configurations_.emplace_back(PendingConfiguration{
      .identifier = cmd.command_header().identifier().Read(),
      .info = L2capChannelConfigurationInfo{
          .direction = direction,
          .connection_handle = channel_->connection_handle(),
          .remote_cid = direction == Direction::kFromHost
                            ? cid
                            : static_cast<uint16_t>(0),
          .local_cid = direction == Direction::kFromController
                           ? cid
                           : static_cast<uint16_t>(0),
          .mtu = mtu,
      }});
}

void L2capSignalingChannel::HandleConfigurationRsp(
    Direction direction, emboss::L2capConfigureRspView cmd) {
  std::lock_guard lock(mutex_);
  Direction request_direction = direction == Direction::kFromHost
                                    ? Direction::kFromController
                                    : Direction::kFromHost;
  uint32_t identifier = cmd.command_header().identifier().Read();
  auto match = [identifier, request_direction](
                   const PendingConfiguration& pending) -> bool {
    return identifier == pending.identifier &&
           request_direction == pending.info.direction;
  };
  PendingConfiguration* pending_it = std::find_if(
      pending_configurations_.begin(), pending_configurations_.end(), match);
  if (pending_it == pending_configurations_.end()) {
    PW_LOG_WARN("No match found for l2cap configuration");
    return;
  }
  if (direction == Direction::kFromHost) {
    pending_it->info.remote_cid = cmd.source_cid().Read();
  } else {
    pending_it->info.local_cid = cmd.source_cid().Read();
  }

  // TODO(b/405201804): Check MTU value in the response
  switch (cmd.result().Read()) {
    case emboss::L2capConfigurationResult::SUCCESS: {
      l2cap_channel_manager_.HandleConfigurationChanged(pending_it->info);
      pending_configurations_.erase(pending_it);
      break;
    }
    case emboss::L2capConfigurationResult::PENDING: {
      break;
    }
    case emboss::L2capConfigurationResult::FAILURE_UNACCEPTABLE_PARAMETERS:
    case emboss::L2capConfigurationResult::FAILURE_REJECTED:
    case emboss::L2capConfigurationResult::FAILURE_UNKNOWN_OPTIONS:
    case emboss::L2capConfigurationResult::FAILURE_FLOW_SPEC_REJECT:
    default: {
      pending_configurations_.erase(pending_it);
    }
  }
}

void L2capSignalingChannel::HandleDisconnection(bool is_request,
                                                uint16_t data_length,
                                                uint16_t local_cid,
                                                uint16_t remote_cid) {
  // Core Spec v7.0, Vol 3, Part A, Sections 4.6 and 4.7: the data length of
  // L2CAP_DISCONNECTION_REQ and L2CAP_DISCONNECTION_RSP is 4 octets (DCID +
  // SCID).
  constexpr uint16_t kExpectedDataLength =
      emboss::L2capDisconnectionReq::IntrinsicSizeInBytes() -
      emboss::L2capSignalingCommandHeader::IntrinsicSizeInBytes();
  static_assert(
      kExpectedDataLength ==
      emboss::L2capDisconnectionRsp::IntrinsicSizeInBytes() -
          emboss::L2capSignalingCommandHeader::IntrinsicSizeInBytes());
  if (data_length != kExpectedDataLength) {
    if (is_request) {
      PW_LOG_WARN(
          "Ignoring L2CAP_DISCONNECTION_REQ with invalid data length %u "
          "(expected %u, connection_handle=%#x)",
          data_length,
          kExpectedDataLength,
          channel_->connection_handle());
    } else {
      PW_LOG_WARN(
          "Ignoring L2CAP_DISCONNECTION_RSP with invalid data length %u "
          "(expected %u, connection_handle=%#x)",
          data_length,
          kExpectedDataLength,
          channel_->connection_handle());
    }
    return;
  }

  l2cap_channel_manager_.HandleDisconnectionComplete(
      L2capStatusTracker::DisconnectParams{
          .connection_handle = channel_->connection_handle(),
          .remote_cid = remote_cid,
          .local_cid = local_cid});
}

void L2capSignalingChannel::HandleDisconnectionReq(
    Direction direction, emboss::L2capDisconnectionReqView cmd) {
  // Core Spec v7.0, Vol 3, Part A, Section 4.6: SCID specifies the endpoint on
  // the device sending the request and DCID specifies the endpoint on the
  // device receiving the request.
  const uint16_t local_cid = direction == Direction::kFromHost
                                 ? cmd.source_cid().Read()
                                 : cmd.destination_cid().Read();
  const uint16_t remote_cid = direction == Direction::kFromHost
                                  ? cmd.destination_cid().Read()
                                  : cmd.source_cid().Read();
  HandleDisconnection(/*is_request=*/true,
                      cmd.command_header().data_length().Read(),
                      local_cid,
                      remote_cid);
}

void L2capSignalingChannel::HandleDisconnectionRsp(
    Direction direction, emboss::L2capDisconnectionRspView cmd) {
  // Core Spec v7.0, Vol 3, Part A, Section 4.7: DCID identifies the endpoint
  // on the device sending the response and SCID identifies the endpoint on the
  // device receiving the response.
  const uint16_t local_cid = direction == Direction::kFromHost
                                 ? cmd.destination_cid().Read()
                                 : cmd.source_cid().Read();
  const uint16_t remote_cid = direction == Direction::kFromHost
                                  ? cmd.source_cid().Read()
                                  : cmd.destination_cid().Read();
  HandleDisconnection(/*is_request=*/false,
                      cmd.command_header().data_length().Read(),
                      local_cid,
                      remote_cid);
}

bool L2capSignalingChannel::HandleFlowControlCreditInd(
    emboss::L2capFlowControlCreditIndView cmd) {
  if (!cmd.IsComplete()) {
    PW_LOG_ERROR(
        "Buffer is too small for L2CAP_FLOW_CONTROL_CREDIT_IND. So will "
        "forward to host without processing.");
    return false;
  }

  std::optional<LockedL2capChannel> found_channel =
      l2cap_channel_manager_.FindChannelByRemoteCid(
          channel_->connection_handle(), cmd.cid().Read());
  if (found_channel) {
    // Core Spec v7.0, Vol 3, Part A, Section 10.1: "If a device receives an
    // L2CAP_FLOW_CONTROL_CREDIT_IND packet with credit value set to zero, the
    // packet shall be ignored."
    if (!cmd.credits().Ok()) {
      return true;
    }

    // Release `channels_mutex_` before `AddTxCredits`, which can call the
    // client's event callback (e.g. `kRxInvalid` on credit overflow). That
    // callback may write to a channel, which also acquires `channels_mutex_`.
    // In sync mode, the borrow keeps the channel alive after the lock is
    // released.
#if PW_BLUETOOTH_PROXY_ASYNC == 0
    internal::BorrowedL2capChannel temp_channel =
        found_channel->channel().Borrow();
#else
    L2capChannel* temp_channel = &found_channel->channel();
#endif  // PW_BLUETOOTH_PROXY_ASYNC == 0
    found_channel.reset();
    std::ignore = temp_channel->AddTxCredits(cmd.credits().Read());
    return true;
  }
  return false;
}

Status L2capSignalingChannel::SendFlowControlCreditInd(
    uint16_t cid,
    uint16_t credits,
    multibuf::MultiBufAllocator& multibuf_allocator) {
  if (cid == 0) {
    PW_LOG_ERROR("Tried to send signaling packet on invalid CID 0x0.");
    return Status::InvalidArgument();
  }
  if (credits == 0) {
    PW_LOG_ERROR("Tried to send L2CAP_FLOW_CONTROL_CREDIT_IND with 0 credits.");
    return Status::InvalidArgument();
  }

  size_t command_size =
      emboss::L2capFlowControlCreditInd::IntrinsicSizeInBytes();
  std::optional<multibuf::MultiBuf> command =
      multibuf_allocator.AllocateContiguous(command_size);
  if (!command.has_value()) {
    PW_LOG_ERROR(
        "btproxy: SendFlowControlCreditInd unable to allocate command buffer "
        "from provided allocator. cid: %#x, credits: %#x",
        cid,
        credits);
    return Status::Unavailable();
  }
  span<uint8_t> command_span =
      span_cast<uint8_t>(command->ContiguousSpan().value());

  Result<emboss::L2capFlowControlCreditIndWriter> command_view =
      MakeEmbossWriter<emboss::L2capFlowControlCreditIndWriter>(command_span);
  PW_CHECK(command_view->IsComplete());

  command_view->command_header().code().Write(
      emboss::L2capSignalingPacketCode::FLOW_CONTROL_CREDIT_IND);
  command_view->command_header().identifier().Write(
      GetNextIdentifierAndIncrement());
  command_view->command_header().data_length().Write(
      emboss::L2capFlowControlCreditInd::IntrinsicSizeInBytes() -
      emboss::L2capSignalingCommandHeader::IntrinsicSizeInBytes());
  command_view->cid().Write(cid);
  command_view->credits().Write(credits);
  PW_CHECK(command_view->Ok());

  StatusWithMultiBuf s = channel_->WriteDuringRx(std::move(*command));

  return s.status;
}

uint8_t L2capSignalingChannel::GetNextIdentifierAndIncrement() {
  std::lock_guard lock(mutex_);
  uint8_t assigned_identifier;
  if (next_identifier_ == UINT8_MAX) {
    next_identifier_ = 1;
    assigned_identifier = UINT8_MAX;
  } else {
    assigned_identifier = next_identifier_++;
  }

  if (channel_) {
    l2cap_channel_manager_.NotifySignalingStateUpdate(
        channel_->connection_handle(), channel_->transport(), next_identifier_);
  }

  return assigned_identifier;
}

void L2capSignalingChannel::SetNextIdentifier(uint8_t next_identifier) {
  std::lock_guard lock(mutex_);
  if (next_identifier == 0) {
    PW_LOG_WARN(
        "Tried to set illegal identifier 0x00. Setting to 0x01 instead.");
    next_identifier_ = 1;
  } else {
    next_identifier_ = next_identifier;
  }
}

uint8_t L2capSignalingChannel::next_identifier() const {
  std::lock_guard lock(mutex_);
  return next_identifier_;
}

}  // namespace pw::bluetooth::proxy
