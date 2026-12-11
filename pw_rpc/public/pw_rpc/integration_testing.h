// Copyright 2021 The Pigweed Authors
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

#include <cstdint>

#include "pw_function/function.h"
#include "pw_rpc/client.h"
#include "pw_status/status.h"

namespace pw::rpc::integration_test {

/// @submodule{pw_rpc,test}

/// The RPC channel ID for integration test RPCs.
inline constexpr uint32_t kChannelId = 1;

/// An injectable pipe interface that may manipulate packets before they are
/// sent to the final destination.
///
/// `ChannelManipulator` allows application-specific packet handling to be
/// injected into the packet processing pipeline for an ingress or egress
/// channel-like pathway. This is particularly useful for integration testing
/// resilience to issues such as packet loss on a usually-reliable transport.
/// RPC server integrations may provide an opportunity to inject a
/// `ChannelManipulator` for this use case.
///
/// A `ChannelManipulator` implementation should not set `send_packet_`
/// directly, as the consumer uses `set_send_packet()` to insert the
/// `ChannelManipulator` into a packet processing path.
class ChannelManipulator {
 public:
  /// Expected function signature of the send callback used by a
  /// `ChannelManipulator` to forward packets to the final destination.
  ///
  /// The argument is a byte span containing the RPC packet to send. Returns
  /// @OK if the packet was sent, or another status on failure.
  using SendCallback = Function<Status(span<const std::byte>)>;

  ChannelManipulator()
      : send_packet_(
            [](span<const std::byte>) { return Status::Unimplemented(); }) {}
  virtual ~ChannelManipulator() {}

  /// Sets the underlying send callback that this `ChannelManipulator` uses to
  /// forward packets to the final destination.
  ///
  /// This should not be called by a `ChannelManipulator` implementation; the
  /// consumer sets the send callback.
  ///
  /// @param[in] send Callback invoked by `send_packet()` to forward packets.
  void set_send_packet(SendCallback&& send) { send_packet_ = std::move(send); }

  /// Processes an incoming packet before optionally sending it.
  ///
  /// Implementations may forward the processed packet, multiple packets, or no
  /// packets via `send_packet()`.
  ///
  /// @param[in] packet Encoded RPC packet bytes to process.
  ///
  /// @returns
  /// * @OK: Packet processing succeeded.
  /// * Other error codes if processing or forwarding failed.
  virtual Status ProcessAndSend(span<const std::byte> packet) = 0;

 protected:
  /// Forwards `payload` to the registered send callback.
  ///
  /// @param[in] payload Encoded RPC packet bytes to send.
  ///
  /// @returns Status returned by the underlying send callback.
  Status send_packet(span<const std::byte> payload) {
    return send_packet_(payload);
  }

 private:
  Function<Status(span<const std::byte>)> send_packet_;
};

/// Registers a `ChannelManipulator` on the integration test client's egress
/// (outgoing) packet path.
///
/// @param[in] new_channel_manipulator Pointer to the manipulator to install, or
///   `nullptr` to clear.
void SetEgressChannelManipulator(ChannelManipulator* new_channel_manipulator);

/// Registers a `ChannelManipulator` on the integration test client's ingress
/// (incoming) packet path.
///
/// @param[in] new_channel_manipulator Pointer to the manipulator to install, or
///   `nullptr` to clear.
void SetIngressChannelManipulator(ChannelManipulator* new_channel_manipulator);

/// Returns the global RPC client for integration test use.
///
/// @returns Reference to the global `Client` instance.
Client& client();

/// Configures options on the socket associated with the integration test
/// client.
///
/// @param[in] level Protocol level at which the option resides (as in
///   `setsockopt`).
/// @param[in] optname Option name to set.
/// @param[in] optval Pointer to the option value buffer.
/// @param[in] optlen Size in bytes of the buffer pointed to by `optval`.
///
/// @returns `0` on success, `EBADF` if the socket is not connected, or `-1` on
///   `setsockopt` error.
int SetClientSockOpt(int level,
                     int optname,
                     const void* optval,
                     unsigned int optlen);

/// Initializes logging and the global RPC client for integration testing using
/// command-line arguments, and starts a background thread that processes
/// incoming packets.
///
/// @param[in] argc Argument count from `main()`.
/// @param[in] argv Argument vector from `main()`, where `argv[1]` is the TCP
///   port number.
/// @param[in] usage_args Usage string logged if `argc < 2`.
///
/// @returns
/// * @OK: The client connected and started processing packets.
/// * @INVALID_ARGUMENT: `argc < 2` or the parsed port is outside `1..65535`.
/// * Other error codes if starting the socket client failed.
Status InitializeClient(int argc,
                        char* argv[],
                        const char* usage_args = "PORT");

/// Initializes logging and the global RPC client for integration testing on the
/// given port, and starts a background thread that processes incoming packets.
///
/// @param[in] port TCP port number (`1..65535`) of the RPC server.
///
/// @returns
/// * @OK: The client connected and started processing packets.
/// * @INVALID_ARGUMENT: `port` is outside `1..65535`.
/// * Other error codes if starting the socket client failed.
Status InitializeClient(int port);

/// Terminates the integration test client and joins the RPC dispatch thread.
void TerminateClient();

/// @endsubmodule

}  // namespace pw::rpc::integration_test
