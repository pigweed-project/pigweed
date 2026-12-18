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

#include "pw_rpc2/write_reservation.h"

#include <cstddef>
#include <optional>
#include <utility>

#include "pw_assert/check.h"
#include "pw_async2/await.h"
#include "pw_async2/try.h"
#include "pw_bytes/span.h"
#include "pw_rpc2/internal/connection_task.h"
#include "pw_rpc2/writer.h"

// These members are defined out of line so that their preconditions can be
// checked with `PW_CHECK`/`PW_DCHECK`, which carry a message but may not be
// used in headers.

namespace pw::rpc2 {
namespace {

RpcStatus SocketClosedStatus(const internal::Call* call) {
  return call != nullptr ? call->ConnectionClosedStatus()
                         : RpcStatus::Disconnected();
}

std::optional<RpcStatus> ClosedCallWriteStatus(const internal::Call* call) {
  if (call == nullptr || (!call->is_write_closed() && !call->is_completed())) {
    return std::nullopt;
  }
  return call->is_completed() && !call->completion_status().ok()
             ? call->completion_status()
             : RpcStatus::WriteClosed();
}

}  // namespace

namespace internal {

async2::Poll<RpcResult<IntrusivePtr<Call>>>
WriteFutureBase::PendWriteAndTakeCall(async2::Context& cx,
                                      const void* message,
                                      SerializeFn serialize) {
  PW_CHECK(is_pendable());

  PW_AWAIT(auto res_result, res_fut_, cx);

  if (!res_result.ok()) {
    return async2::Ready(RpcResult<IntrusivePtr<Call>>(res_result.status()));
  }

  WriteReservation res = std::move(*res_result);

  size_t size_bytes = 0;
  if (serialize != nullptr) {
    RpcResult<size_t> serialized = serialize(message, res);
    if (!serialized.ok()) {
      return async2::Ready(RpcResult<IntrusivePtr<Call>>(serialized.status()));
    }
    size_bytes = *serialized;
  } else {
    // `serialize` is null only for header-only packets (`WriteFuture<void>`),
    // which are reserved with a payload size of 0.
    PW_DASSERT(res.size() == 0);
  }

  return async2::Ready(res.CommitAndTakeCall(size_bytes));
}

async2::Poll<RpcStatus> WriteFutureBase::PendWrite(async2::Context& cx,
                                                   const void* message,
                                                   SerializeFn serialize) {
  PW_TRY_READY_ASSIGN(RpcResult<IntrusivePtr<Call>> result,
                      PendWriteAndTakeCall(cx, message, serialize));
  return async2::Ready(result.status());
}

RpcResult<IntrusivePtr<Call>> WriteReservationBase::CommitAndTakeCall(
    size_t size_bytes) {
  if (!is_active()) {
    return RpcStatus::WriteClosed();
  }
  PW_CHECK_UINT_LE(size_bytes, size());

  // The call ended while this reservation was held: its terminal packet was
  // sent first, or it was cancelled, completed by the peer, or retired. The
  // peer has forgotten the call, so this packet would only arrive as a stray.
  if (const std::optional<RpcStatus> closed =
          ClosedCallWriteStatus(call_.get());
      closed.has_value()) {
    reservation_.Cancel();
    ReleaseCall(/*committed=*/false);
    return *closed;
  }

  const std::optional<size_t> packet_size =
      packet_.EncodeHeader(reservation_, size_bytes);
  // The header always fits: the reservation was sized to hold it, and
  // `size_bytes` is bounded by `size()`.
  PW_CHECK(packet_size.has_value(),
           "Failed to encode the header of an RPC packet that was reserved "
           "with room for it");
  if (!reservation_.Commit(*packet_size)) {
    // The socket closed.
    const RpcStatus status = SocketClosedStatus(call_.get());
    ReleaseCall(/*committed=*/false);
    return status;
  }
  return ReleaseCall(/*committed=*/true);
}

IntrusivePtr<Call> WriteReservationBase::ReleaseCall(bool committed) {
  if (call_ == nullptr) {
    return nullptr;
  }
  IntrusivePtr<Call> call = std::move(call_);
  if (committed && packet_.type().is_start()) {
    call->MarkStarted();
  }
  if (packet_.closes_stream()) {
    if (committed) {
      call->CommitTerminalWrite();
    } else {
      call->AbandonTerminalWrite();
    }
  } else {
    call->EndPendingWrite();
  }
  return call;
}

ConstByteSpan WriteReservationBase::PayloadSpan() const {
  PW_DCHECK(is_active(),
            "WriteReservation accessed after Commit(), Drop(), or move");
  if (!packet_.type().has_payload()) {
    return {};
  }
  return ConstByteSpan(reservation_).subspan(packet_.payload_offset());
}

}  // namespace internal

async2::Poll<RpcResult<WriteReservation>> ReserveWriteFuture::Pend(
    async2::Context& cx) {
  PW_CHECK(is_pendable());
  if (call_ != nullptr && call_->is_attached()) {
    PW_CHECK(cx.IsSameDispatcher(call_->connection_task()),
             "pw_rpc2 futures must be polled from the designated pw_rpc2 "
             "dispatcher");
  }

  if (!status_.ok()) {
    mark_complete();
    return async2::Ready(RpcResult<WriteReservation>(status_));
  }

  if (const std::optional<RpcStatus> closed =
          ClosedCallWriteStatus(call_.get());
      closed.has_value()) {
    reserve_fut_ = transport::ReserveWriteFuture();
    AbandonPendingWrite();
    mark_complete();
    return async2::Ready(RpcResult<WriteReservation>(*closed));
  }

  PW_AWAIT(auto write_res, reserve_fut_, cx);
  mark_complete();

  if (!write_res.has_value()) {
    // The transport resolves a reservation to `std::nullopt` only when the
    // socket has closed.
    const RpcStatus status = SocketClosedStatus(call_.get());
    AbandonPendingWrite();
    return async2::Ready(RpcResult<WriteReservation>(status));
  }

  if (const std::optional<RpcStatus> closed =
          ClosedCallWriteStatus(call_.get());
      closed.has_value()) {
    write_res->Cancel();
    AbandonPendingWrite();
    return async2::Ready(RpcResult<WriteReservation>(*closed));
  }

  return async2::Ready(RpcResult<WriteReservation>(
      WriteReservation(std::move(*write_res), packet_, std::move(call_))));
}

}  // namespace pw::rpc2
