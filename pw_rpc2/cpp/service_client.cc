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

#define PW_LOG_MODULE_NAME "RPC2"
#define PW_LOG_LEVEL PW_RPC2_LOG_LEVEL

#include "pw_rpc2/service_client.h"

#include <cstddef>
#include <cstdint>
#include <utility>

#include "pw_assert/check.h"
#include "pw_async2/try.h"
#include "pw_log/log.h"
#include "pw_rpc2/internal/call.h"
#include "pw_rpc2/internal/config.h"
#include "pw_rpc2/internal/generated_service_client.h"
#include "pw_rpc2/internal/packet.h"
#include "pw_rpc2/method_type.h"
#include "pw_rpc2/status.h"
#include "pw_rpc2/write_reservation.h"

namespace pw::rpc2::internal {

void UnaryFutureBase::Cancel() {
  if (req_fut_.is_pendable()) {
    // The request has not been sent, so cancelling sends nothing. The pending
    // request then fails to commit and resolves to the call's status.
    req_fut_.res_fut_.CancelCall();
    return;
  }
  response_fut_.Cancel();
}

async2::Poll<RpcResult<ConstBuf>> UnaryFutureBase::PendRaw(
    async2::Context& cx, const void* request, SerializeFn serialize) {
  PW_CHECK(is_pendable());

  if (req_fut_.is_pendable()) {
    PW_TRY_READY_ASSIGN(RpcResult<IntrusivePtr<Call>> call,
                        req_fut_.PendWriteAndTakeCall(cx, request, serialize));
    if (!call.ok()) {
      mark_complete();
      return async2::Ready(RpcResult<ConstBuf>(call.status()));
    }
    response_fut_ = CallAccess::Create<RawResponseFuture>(std::move(*call));
  }
  PW_TRY_READY_ASSIGN(RpcResult<ConstBuf> response, response_fut_.Pend(cx));
  mark_complete();
  return async2::Ready(std::move(response));
}

void UnaryFutureBase::PendAndDeserialize(async2::Context& cx,
                                         const void* request,
                                         SerializeFn serialize,
                                         void* result_out,
                                         DeserializeFn deserialize) {
  if (async2::Poll<RpcResult<ConstBuf>> poll = PendRaw(cx, request, serialize);
      poll.IsReady()) {
    if (poll->ok()) {
      deserialize(result_out, ConstByteSpan(**poll));
    } else {
      deserialize(result_out, poll->status());
    }
  }
}

ReserveWriteFuture GeneratedServiceClient::StartCall(
    uint32_t method_id,
    MethodType type,
    const void* request,
    RequestSizeFn size_request,
    size_t max_message_size) const {
  if (!client().is_open()) {
    return ReserveWriteFuture::Failed(client().close_status());
  }
  IntrusivePtr<Call> call = client().CreateCall();
  if (call == nullptr) {
    PW_LOG_DEBUG(
        "Failed to allocate a call for method 0x%08x in service 0x%08x",
        static_cast<unsigned>(method_id),
        static_cast<unsigned>(service_id()));
    return ReserveWriteFuture::Failed(RpcStatus::ResourceExhausted());
  }

  // Unary and client-streaming RPCs are answered by a single response packet.
  // Flag the call so that any other response is detected as a method type
  // mismatch rather than misread.
  if (!HasServerStream(type)) {
    call->ExpectSingleResponse();
  }

  // Unary and server-streaming calls send one packet, which carries the
  // request and closes the client stream. Client- and bidirectional-streaming
  // calls send a start packet with no payload and leave the stream open.
  const bool single_request = !HasClientStream(type);
  size_t payload_size = max_message_size;
  if (size_request != nullptr) {
    payload_size = size_request(
        request, call->max_write_size_bytes(sizeof(RequestWireFormat)));
    if (payload_size == kInvalidReservationSize) {
      return ReserveWriteFuture::Failed(RpcStatus::DataError());
    }
  }
  RpcResult<transport::ReserveWriteFuture> reservation =
      call->ReserveWrite(sizeof(RequestWireFormat), payload_size);
  if (!reservation.ok()) {
    return ReserveWriteFuture::Failed(reservation.status());
  }

  const uint32_t call_id = call->call_id();
  return single_request
             ? ReserveWriteFuture::StartUnary(std::move(reservation),
                                              call_id,
                                              service_id(),
                                              method_id,
                                              std::move(call))
             : ReserveWriteFuture::StartStream(std::move(reservation),
                                               call_id,
                                               service_id(),
                                               method_id,
                                               std::move(call));
}

}  // namespace pw::rpc2::internal
