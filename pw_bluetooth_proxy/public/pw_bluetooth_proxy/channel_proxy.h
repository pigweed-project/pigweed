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

#pragma once

#include "pw_bluetooth_proxy/internal/logical_transport.h"  // IWYU pragma: export
#include "pw_bluetooth_proxy/l2cap_channel_common.h"

namespace pw::bluetooth::proxy {

/// ChannelProxy is the client API for an intercepted L2CAP channel.
///
/// In sync mode (`PW_BLUETOOTH_PROXY_ASYNC == 0`), destroying a `ChannelProxy`
/// blocks until its callbacks running on other threads return, and no
/// callbacks run after that. Do not destroy it while holding a lock that its
/// callbacks acquire, or from a thread that a callback waits on. Destroying it
/// from within one of its own callbacks is allowed; it then waits only for
/// callbacks running on other threads.
///
/// In async mode (`PW_BLUETOOTH_PROXY_ASYNC != 0`), callbacks run on the
/// dispatcher thread, except that `~ProxyHost()` sends close events on the
/// thread that destroys the proxy. Destroying an open `ChannelProxy` on any
/// other thread blocks until the dispatcher thread finishes what it is running,
/// which includes any callback of this channel that has already started, and
/// possibly other pending tasks. No callbacks run after that. The dispatcher
/// must be running. Do not destroy it while holding a lock that any task or
/// callback on the dispatcher thread acquires, or from a thread that one of
/// them waits on. Destroying it on the dispatcher thread, including from
/// within one of its own callbacks, does not block.
class ChannelProxy {
 public:
  virtual ~ChannelProxy() = default;

  /// Send a payload to the remote peer.
  ///
  /// @param[in] payload The client payload to be sent. Payload will be
  /// destroyed once its data has been used.
  ///
  /// @returns A `StatusWithMultiBuf` with one of the statuses below. If status
  /// is not @OK then payload is also returned in `StatusWithMultiBuf`.
  /// * @OK: Packet was successfully queued for send.
  /// * @UNAVAILABLE: Channel could not acquire the resources to queue
  ///   the send at this time (transient error). If an `event_fn` has been
  ///   provided it will be called with `L2capChannelEvent::kWriteAvailable`
  ///   when there is queue space available again.
  /// * @INVALID_ARGUMENT: Payload is too large.
  /// * @FAILED_PRECONDITION: Channel is not `State::kRunning`.
  /// * @UNIMPLEMENTED: Channel does not support `Write(MultiBuf)`.
  StatusWithMultiBuf Write(multibuf::MultiBuf&& payload) {
    return DoWrite(std::move(payload));
  }

  /// Determine if channel is ready to accept one or more Write payloads.
  ///
  /// @returns
  /// * @OK: Channel is ready to accept one or more `Write` payloads.
  /// * @UNAVAILABLE: Channel does not yet have the resources to queue a Write
  ///   at this time (transient error). If an `event_fn` has been provided it
  ///   will be called with `L2capChannelEvent::kWriteAvailable` when there is
  ///   queue space available again.
  /// * @FAILED_PRECONDITION: Channel is not `State::kRunning`.
  Status IsWriteAvailable() { return DoIsWriteAvailable(); }

  /// Send an L2CAP_FLOW_CONTROL_CREDIT_IND signaling packet to dispense the
  /// remote peer additional L2CAP connection-oriented channel credits for this
  /// channel.
  ///
  /// @param[in] additional_rx_credits Number of credits to dispense.
  ///
  /// @returns
  /// * @OK: The packet was sent.
  /// * @UNAVAILABLE: Send could not be queued due to lack of memory in the
  ///   client-provided rx_multibuf_allocator (transient error).
  /// * @INVALID_ARGUMENT: `additional_rx_credits` is zero.
  /// * @FAILED_PRECONDITION: Channel is not `State::kRunning`.
  Status SendAdditionalRxCredits(uint16_t additional_rx_credits) {
    return DoSendAdditionalRxCredits(additional_rx_credits);
  }

 private:
  virtual StatusWithMultiBuf DoWrite(multibuf::MultiBuf&& payload) = 0;

  virtual Status DoIsWriteAvailable() = 0;

  virtual Status DoSendAdditionalRxCredits(uint16_t additional_rx_credits) = 0;
};

}  // namespace pw::bluetooth::proxy
