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

#include "pw_rpc2/internal/client_connection_task.h"

#include <mutex>
#include <utility>

#include "pw_assert/check.h"
#include "pw_log/log.h"
#include "pw_rpc2/internal/config.h"

namespace pw::rpc2::internal {

ClientConnectionTask::ClientConnectionTask(
    EstablishedConnection established_connection, Allocator& allocator)
    : ConnectionTask(
          std::move(established_connection), allocator, EndpointRole::kClient) {
}

ClientConnectionTask::~ClientConnectionTask() {
  Teardown();
  OnClosed();
}

uint32_t ClientConnectionTask::NewCallId() {
  if (next_call_id_ == kMaxCallId) {
    PW_LOG_DEBUG("Client call IDs exhausted; closing the connection");
    CloseConnection(RpcStatus::Disconnected());
    return kMaxCallId;
  }
  return next_call_id_++;
}

void ClientConnectionTask::RequestClose(ControlFuture* future) {
  bool wake = false;
  {
    std::lock_guard lock(ControlLock());
    switch (close_state_.load(std::memory_order_relaxed)) {
      case CloseState::kClosed:
        if (future != nullptr) {
          future->ResolveLocked(RpcStatus());
        }
        return;
      case CloseState::kOpen:
        close_state_.store(CloseState::kClosing, std::memory_order_release);
        wake = true;
        break;
      case CloseState::kClosing:
        break;
    }
    if (future != nullptr) {
      close_futures_.Push(*future);
    }
  }
  // Wake outside of `ControlLock()`, which is shared by every connection. The
  // caller holds a reference to this task, so it outlives the wake.
  if (wake) {
    Wake();
  }
}

ControlFuture ClientConnectionTask::Close() {
  ControlFuture future(/*listener=*/nullptr);
  RequestClose(&future);
  return future;
}

void ClientConnectionTask::CloseBlocking() {
  RequestClose(/*future=*/nullptr);
  BlockingJoin();
}

void ClientConnectionTask::ReleaseUserHandle() {
  if (user_handles_.fetch_sub(1, std::memory_order_acq_rel) != 1) {
    return;
  }
  // The last handle is gone, so nothing can reach the connection to close it.
  RequestClose(/*future=*/nullptr);
}

void ClientConnectionTask::OnClosing() {
  CloseState expected = CloseState::kOpen;
  // Release: publishes state_ and close_status_ updates from
  // CloseConnection() before marking close_state_ kClosing; pairs with the
  // acquire loads in is_open() and PollOpenConnection().
  close_state_.compare_exchange_strong(expected,
                                       CloseState::kClosing,
                                       std::memory_order_release,
                                       std::memory_order_relaxed);
}

void ClientConnectionTask::OnClosed() {
  std::lock_guard lock(ControlLock());
  if (close_state_.exchange(CloseState::kClosed, std::memory_order_acq_rel) ==
      CloseState::kClosed) {
    return;
  }
  close_futures_.ResolveAllWith(
      [](ControlFuture& future)
          PW_NO_LOCK_SAFETY_ANALYSIS { future.ResolveLocked(RpcStatus()); });
}

bool ClientConnectionTask::PollOpenConnection(async2::Context& cx) {
  // Checked every poll rather than latched, because the close may be requested
  // by any thread at any point.
  // Acquire: pairs with the release CAS in RequestClose() and OnClosing() so
  // caller or close state preceding kClosing is visible on the dispatcher
  // thread before CloseConnection() runs.
  if (close_state_.load(std::memory_order_acquire) == CloseState::kClosing) {
    CloseConnection(RpcStatus::Closed());
    return false;
  }
  return PendPackets(cx);
}

void ClientConnectionTask::HandleIncomingRequest(InboundPacket&&) {
  // ConnectionTask rejects requests sent to a client before dispatching them.
  PW_CRASH("Client received a request");
}

}  // namespace pw::rpc2::internal
