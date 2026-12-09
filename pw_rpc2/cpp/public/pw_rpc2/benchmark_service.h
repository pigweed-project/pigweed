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
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>

#include "pw_async2/await.h"
#include "pw_async2/context.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_buf/buf.h"
#include "pw_bytes/endian.h"
#include "pw_bytes/span.h"
#include "pw_rpc2/benchmark.raw.rpc2.h"
#include "pw_rpc2/reader.h"
#include "pw_rpc2/service.h"
#include "pw_rpc2/status.h"
#include "pw_rpc2/write_reservation.h"
#include "pw_rpc2/writer.h"

namespace pw::rpc2 {

/// @submodule{pw_rpc2,testing}

/// Little-endian binary control header carried at the start of raw payloads for
/// `BenchmarkService::Upload` and `BenchmarkService::Download`.
///
/// Fields are serialized as three packed little-endian `uint32_t` values
/// (`kEncodedSizeBytes` = `12` bytes, matching `pw_rpc2`'s little-endian wire
/// format) directly inside zero-copy `WriteReservation` buffers. This isolates
/// core `pw_rpc2` packet framing, call dispatch, and transport flow-control
/// overhead from `pw_protobuf` serialization costs while remaining portable
/// across endpoints of any endianness.
struct StreamControlHeader {
  /// Encoded wire size of a `StreamControlHeader` in bytes (`3 * 4 = 12`).
  static constexpr size_t kEncodedSizeBytes = 3 * sizeof(uint32_t);

  /// Number of stream messages to send (`Download` request) or count of
  /// messages received by the server (`Upload` response).
  uint32_t num_packets = 0;

  /// Number of cooperative dispatcher poll yields (`cx.ReEnqueue()`) inserted
  /// before each read (`Upload`, read from the first request message) or each
  /// write (`Download`, read from the opening request).
  ///
  /// The effect of yielding depends on concurrent system load: on an otherwise
  /// idle target this primarily measures dispatcher re-enqueue and
  /// task-switching latency, whereas under concurrent tasks it interleaves RPC
  /// handling with other work. Cooperative yielding does not model transport
  /// backpressure—to benchmark actual backpressure, constrain the transport's
  /// buffer/queue capacity or run concurrent workloads on the target.
  uint32_t delay_cycles = 0;

  /// Per-packet response payload size in bytes for `Download`. A value of `0`
  /// defaults to `sizeof(BenchmarkResponse)` (`64` bytes).
  uint32_t payload_size = 0;

  /// Encodes this header in little-endian byte order into `dest`.
  ///
  /// @returns `true` if `dest` is at least `kEncodedSizeBytes` bytes and the
  /// header was written; `false` otherwise.
  [[nodiscard]] bool Encode(ByteSpan dest) const {
    if (dest.size() < kEncodedSizeBytes) {
      return false;
    }
    bytes::CopyInOrder(endian::little, num_packets, dest.data());
    bytes::CopyInOrder(
        endian::little, delay_cycles, dest.data() + sizeof(uint32_t));
    bytes::CopyInOrder(
        endian::little, payload_size, dest.data() + 2 * sizeof(uint32_t));
    return true;
  }

  /// Decodes a little-endian `StreamControlHeader` from `src`.
  ///
  /// @returns The decoded header, or `std::nullopt` if `src` is shorter than
  /// `kEncodedSizeBytes` bytes.
  [[nodiscard]] static std::optional<StreamControlHeader> Decode(
      ConstByteSpan src) {
    if (src.size() < kEncodedSizeBytes) {
      return std::nullopt;
    }
    StreamControlHeader header{};
    header.num_packets =
        bytes::ReadInOrder<uint32_t>(endian::little, src.data());
    header.delay_cycles = bytes::ReadInOrder<uint32_t>(
        endian::little, src.data() + sizeof(uint32_t));
    header.payload_size = bytes::ReadInOrder<uint32_t>(
        endian::little, src.data() + 2 * sizeof(uint32_t));
    return header;
  }
};

/// Default fixed-size (`64`-byte) raw request payload buffer for sizing
/// benchmark write reservations.
struct BenchmarkRequest {
  /// Raw request bytes.
  std::byte data[64];
};

/// Default fixed-size (`64`-byte) raw response payload buffer for sizing
/// benchmark responses.
struct BenchmarkResponse {
  /// Raw response bytes.
  std::byte data[64];
};

/// Generated raw client for the `pw.rpc2.benchmark.Benchmark` service.
using BenchmarkClient = benchmark::pw_rpc2::raw::Benchmark::Client;

/// Raw `pw_rpc2` service for microbenchmarking unary latency, streaming
/// goodput, and transport flow control.
///
/// All methods operate on opaque raw byte spans using little-endian
/// `StreamControlHeader` encodings (rather than Protobuf wire encoding):
///
/// - **`Echo`**: Echoes the incoming payload bytes verbatim (including `0`-byte
///   payloads).
/// - **`Upload`**: Reads client-streamed messages until `kEndOfStream`. If the
///   first message contains at least `StreamControlHeader::kEncodedSizeBytes`
///   bytes, decodes little-endian `delay_cycles` and performs that many
///   cooperative dispatcher poll yields before each subsequent read. On
///   `kEndOfStream`, responds with a `sizeof(BenchmarkResponse)` (`64`-byte)
///   zero-padded payload starting with a little-endian `StreamControlHeader`
///   whose `num_packets` is set to the received message count. On any
///   non-`kEndOfStream` read error, completes without sending a response.
/// - **`Download`**: If the opening request contains at least
///   `StreamControlHeader::kEncodedSizeBytes` bytes, decodes little-endian
///   `num_packets`, `delay_cycles`, and `payload_size` (where `0` defaults to
///   `sizeof(BenchmarkResponse)` = `64` bytes); shorter requests send `0`
///   packets and finish immediately. Performs `delay_cycles` cooperative
///   dispatcher poll yields before each write, fills each payload byte with
///   `sent_count & 0xFF`, and finishes the stream after `num_packets` messages
///   (or completes immediately if any `ReserveWrite()` or `Commit()` fails).
/// - **`BidirectionalEcho`**: Echoes each incoming message verbatim back on the
///   response stream until `kEndOfStream`, then finishes. Completes immediately
///   on any read, `ReserveWrite()`, or `Commit()` error.
class BenchmarkService
    : public benchmark::pw_rpc2::raw::Benchmark::Service<BenchmarkService> {
 public:
  /// Constructs a `BenchmarkService`.
  constexpr BenchmarkService() = default;

  /// Future handling a single `Benchmark::Echo` unary RPC.
  ///
  /// Reserves a response buffer matching `payload.size()`, copies `payload`
  /// verbatim into the write reservation, and commits it.
  class EchoFuture {
   public:
    /// Output type of `Pend()`.
    using value_type = void;

    /// Constructs an empty, non-pendable `EchoFuture`.
    constexpr EchoFuture() = default;

    /// Constructs an `EchoFuture` for a single unary `Echo` call.
    EchoFuture(ConstBuf payload, RawUnaryWriter responder)
        : state_(async2::FutureState::kPending),
          responder_(std::move(responder)),
          payload_(std::move(payload)) {}

    /// Returns `true` if `Pend()` can be called on this future.
    [[nodiscard]] constexpr bool is_pendable() const {
      return state_.is_pendable();
    }

    /// Returns `true` if the `Echo` call has finished.
    [[nodiscard]] constexpr bool is_complete() const {
      return state_.is_complete();
    }

    /// Advances the `Echo` response reservation and commit.
    async2::Poll<> Pend(async2::Context& cx) {
      if (!res_fut_.is_pendable()) {
        res_fut_ = responder_.ReserveFinish(payload_.size());
      }
      PW_AWAIT(RpcResult<WriteReservation> res, res_fut_, cx);
      if (res.ok()) {
        if (!payload_.empty()) {
          std::memcpy(res->data(), payload_.data(), payload_.size());
        }
        static_cast<void>(res->Commit(payload_.size()));
      }
      state_.MarkComplete();
      return async2::Ready();
    }

   private:
    async2::FutureState state_;
    RawUnaryWriter responder_;
    ConstBuf payload_;
    ReserveWriteFuture res_fut_;
  };

  /// Future handling a single `Benchmark::Upload` client-streaming RPC.
  ///
  /// Decodes `delay_cycles` from the leading little-endian
  /// `StreamControlHeader` of the first message (if present), counts all
  /// received messages until `kEndOfStream`, and replies with a `64`-byte
  /// zero-padded payload starting with a little-endian `StreamControlHeader`
  /// with `num_packets` set to the received message count.
  class UploadFuture {
   public:
    /// Output type of `Pend()`.
    using value_type = void;

    /// Constructs an empty, non-pendable `UploadFuture`.
    constexpr UploadFuture() = default;

    /// Constructs an `UploadFuture` for a single client-streaming `Upload`
    /// call.
    UploadFuture(RawReader reader, RawUnaryWriter responder)
        : state_(async2::FutureState::kPending),
          reader_(std::move(reader)),
          responder_(std::move(responder)) {}

    /// Returns `true` if `Pend()` can be called on this future.
    [[nodiscard]] constexpr bool is_pendable() const {
      return state_.is_pendable();
    }

    /// Returns `true` if the `Upload` call has finished.
    [[nodiscard]] constexpr bool is_complete() const {
      return state_.is_complete();
    }

    /// Advances reading client packets, optional cooperative poll yields, and
    /// sending the final summary response.
    async2::Poll<> Pend(async2::Context& cx) {
      while (!finishing_) {
        if (!read_fut_.is_pendable()) {
          if (current_delay_ < delay_cycles_) {
            current_delay_++;
            cx.ReEnqueue();
            return async2::Pending();
          }
          current_delay_ = 0;
          read_fut_ = reader_.Read();
        }
        PW_AWAIT(RpcResult<ConstBuf> msg, read_fut_, cx);
        if (!msg.ok()) {
          if (!msg.status().IsEndOfStream()) {
            state_.MarkComplete();
            return async2::Ready();
          }
          finishing_ = true;
          res_fut_ = responder_.ReserveFinish(sizeof(BenchmarkResponse));
          break;
        }
        if (packets_received_ == 0) {
          if (std::optional<StreamControlHeader> header =
                  StreamControlHeader::Decode(
                      ConstByteSpan(msg->data(), msg->size()));
              header.has_value()) {
            delay_cycles_ = header->delay_cycles;
          }
        }
        packets_received_++;
      }

      PW_AWAIT(RpcResult<WriteReservation> res, res_fut_, cx);
      if (res.ok()) {
        std::memset(res->data(), 0, sizeof(BenchmarkResponse));
        StreamControlHeader header{};
        header.num_packets = packets_received_;
        static_cast<void>(
            header.Encode(ByteSpan(res->data(), sizeof(BenchmarkResponse))));
        static_cast<void>(res->Commit(sizeof(BenchmarkResponse)));
      }
      state_.MarkComplete();
      return async2::Ready();
    }

   private:
    async2::FutureState state_;
    RawReader reader_;
    RawUnaryWriter responder_;
    uint32_t packets_received_ = 0;
    uint32_t delay_cycles_ = 0;
    uint32_t current_delay_ = 0;
    bool finishing_ = false;
    RawReadFuture read_fut_;
    ReserveWriteFuture res_fut_;
  };

  /// Future handling a single `Benchmark::Download` server-streaming RPC.
  ///
  /// Decodes little-endian `StreamControlHeader` (`num_packets`,
  /// `delay_cycles`, `payload_size`, where `0` means
  /// `sizeof(BenchmarkResponse)` = `64` bytes) from the request payload,
  /// streams `num_packets` messages filled with `sent_count & 0xFF`, and
  /// finishes the stream. Requests shorter than
  /// `StreamControlHeader::kEncodedSizeBytes` send `0` packets.
  class DownloadFuture {
   public:
    /// Output type of `Pend()`.
    using value_type = void;

    /// Constructs an empty, non-pendable `DownloadFuture`.
    constexpr DownloadFuture() = default;

    /// Constructs a `DownloadFuture` from the opening request `payload` and
    /// response `writer`.
    DownloadFuture(ConstBuf payload, RawWriter writer)
        : state_(async2::FutureState::kPending), responder_(std::move(writer)) {
      if (std::optional<StreamControlHeader> header =
              StreamControlHeader::Decode(
                  ConstByteSpan(payload.data(), payload.size()));
          header.has_value()) {
        header_ = *header;
      }
    }

    /// Returns `true` if `Pend()` can be called on this future.
    [[nodiscard]] constexpr bool is_pendable() const {
      return state_.is_pendable();
    }

    /// Returns `true` if the `Download` call has finished.
    [[nodiscard]] constexpr bool is_complete() const {
      return state_.is_complete();
    }

    /// Advances streaming response packets, optional cooperative poll yields,
    /// and closing the server stream.
    async2::Poll<> Pend(async2::Context& cx) {
      while (sent_count_ < header_.num_packets) {
        const size_t payload_bytes = header_.payload_size > 0
                                         ? header_.payload_size
                                         : sizeof(BenchmarkResponse);
        if (!res_fut_.is_pendable()) {
          if (current_delay_ < header_.delay_cycles) {
            current_delay_++;
            cx.ReEnqueue();
            return async2::Pending();
          }
          current_delay_ = 0;
          res_fut_ = responder_.ReserveWrite(payload_bytes);
        }
        PW_AWAIT(RpcResult<WriteReservation> res, res_fut_, cx);
        if (!res.ok()) {
          state_.MarkComplete();
          return async2::Ready();
        }
        if (payload_bytes > 0) {
          std::memset(
              res->data(), static_cast<int>(sent_count_ & 0xFF), payload_bytes);
        }
        if (!res->Commit(payload_bytes).ok()) {
          state_.MarkComplete();
          return async2::Ready();
        }
        sent_count_++;
      }

      if (!close_fut_.is_pendable()) {
        close_fut_ = responder_.Finish();
      }
      PW_AWAIT(RpcStatus status, close_fut_, cx);
      static_cast<void>(status);
      state_.MarkComplete();
      return async2::Ready();
    }

   private:
    async2::FutureState state_;
    RawWriter responder_;
    StreamControlHeader header_{};
    uint32_t sent_count_ = 0;
    uint32_t current_delay_ = 0;
    ReserveWriteFuture res_fut_;
    WriteFuture<> close_fut_;
  };

  /// Future handling a single `Benchmark::BidirectionalEcho` RPC.
  ///
  /// Echoes each incoming raw payload verbatim on the response stream until
  /// client `kEndOfStream`, then finishes the response stream.
  class BidirectionalEchoFuture {
   public:
    /// Output type of `Pend()`.
    using value_type = void;

    /// Constructs an empty, non-pendable `BidirectionalEchoFuture`.
    constexpr BidirectionalEchoFuture() = default;

    /// Constructs a `BidirectionalEchoFuture` for a bidirectional stream call.
    BidirectionalEchoFuture(RawReader reader, RawWriter writer)
        : state_(async2::FutureState::kPending),
          reader_(std::move(reader)),
          writer_(std::move(writer)) {}

    /// Returns `true` if `Pend()` can be called on this future.
    [[nodiscard]] constexpr bool is_pendable() const {
      return state_.is_pendable();
    }

    /// Returns `true` if the `BidirectionalEcho` call has finished.
    [[nodiscard]] constexpr bool is_complete() const {
      return state_.is_complete();
    }

    /// Advances reading incoming payloads, echoing them back on the response
    /// stream, and closing when the client stream ends.
    async2::Poll<> Pend(async2::Context& cx) {
      while (true) {
        if (current_payload_ != nullptr) {
          if (!res_fut_.is_pendable()) {
            res_fut_ = writer_.ReserveWrite(current_payload_.size());
          }
          PW_AWAIT(RpcResult<WriteReservation> res, res_fut_, cx);
          if (!res.ok()) {
            current_payload_ = nullptr;
            state_.MarkComplete();
            return async2::Ready();
          }
          if (!current_payload_.empty()) {
            std::memcpy(
                res->data(), current_payload_.data(), current_payload_.size());
          }
          const RpcStatus commit_status = res->Commit(current_payload_.size());
          current_payload_ = nullptr;
          if (!commit_status.ok()) {
            state_.MarkComplete();
            return async2::Ready();
          }
        }

        if (read_closed_) {
          if (!close_fut_.is_pendable()) {
            close_fut_ = writer_.Finish();
          }
          PW_AWAIT(RpcStatus status, close_fut_, cx);
          static_cast<void>(status);
          state_.MarkComplete();
          return async2::Ready();
        }

        if (!read_fut_.is_pendable()) {
          read_fut_ = reader_.Read();
        }
        PW_AWAIT(RpcResult<ConstBuf> msg, read_fut_, cx);
        if (!msg.ok()) {
          if (msg.status().IsEndOfStream()) {
            read_closed_ = true;
            continue;
          }
          state_.MarkComplete();
          return async2::Ready();
        }

        current_payload_ = std::move(*msg);
      }
    }

   private:
    async2::FutureState state_;
    RawReader reader_;
    RawWriter writer_;
    ConstBuf current_payload_;
    RawReadFuture read_fut_;
    ReserveWriteFuture res_fut_;
    WriteFuture<> close_fut_;
    bool read_closed_ = false;
  };
};

static_assert(async2::Future<BenchmarkService::EchoFuture>);
static_assert(async2::Future<BenchmarkService::UploadFuture>);
static_assert(async2::Future<BenchmarkService::DownloadFuture>);
static_assert(async2::Future<BenchmarkService::BidirectionalEchoFuture>);

/// @endsubmodule

}  // namespace pw::rpc2
