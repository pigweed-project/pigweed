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
#include <type_traits>
#include <utility>

#include "pw_async2/future_timeout.h"
#include "pw_async2/poll.h"
#include "pw_async2/system_time_provider.h"
#include "pw_async2/time_provider.h"
#include "pw_buf/buf.h"
#include "pw_chrono/system_clock.h"
#include "pw_rpc2/internal/serialize.h"
#include "pw_rpc2/reader.h"
#include "pw_rpc2/status.h"
#include "pw_rpc2/write_reservation.h"
#include "pw_rpc2/writer.h"

namespace pw::rpc2 {
namespace internal {

// Resolves a timed-out RPC future to `kDeadlineExceeded`. Works for any RPC
// future whose value type is constructible from an `RpcStatus`, such as
// `RpcResult<T>` or `RpcStatus`.
template <typename T>
struct DeadlineExceededResolution {
  using value_type = T;

  constexpr async2::Poll<T> operator()() const {
    return async2::Ready<T>(std::in_place, RpcStatus::DeadlineExceeded());
  }
};

}  // namespace internal

/// @submodule{pw_rpc2,client}

/// Wraps an RPC future so that it resolves to `kDeadlineExceeded` if it has
/// not completed within `timeout`, as measured by `time_provider`.
///
/// The timeout countdown starts immediately when `WithTimeout()` is called
/// (via `time_provider.WaitFor(timeout)`), not on the first `Pend()`.
/// `time_provider` must outlive the returned future.
///
/// To give every read or write of a stream a timeout, pass a `Reader` or
/// `Writer` instead of a future. See `TimeoutReader` and `TimeoutWriter`.
///
/// The returned future has the same `value_type` as `future`. On timeout, the
/// wrapped future is destroyed. What that does depends on the future:
///
/// * A `UnaryFuture` or `ResponseFuture`: the call is cancelled. If the request
///   was already sent, the server is notified.
/// * A future that starts a streaming call, such as a `ServerStreamFuture`:
///   the call is never started.
/// * A stream's `ReadFuture` or `WriteFuture`: only that read or write is given
///   up. The call is not cancelled.
///
/// @param[in] future An rvalue RPC future whose `value_type` is constructible
///   from `RpcStatus`.
/// @param[in] time_provider Clock source used to measure `timeout`. Must
///   outlive the returned future.
/// @param[in] timeout Maximum duration to wait before resolving to
///   `kDeadlineExceeded`.
/// @returns A future with the same `value_type` as `future` that resolves to
///   `kDeadlineExceeded` if `timeout` expires first.
template <
    typename RpcFuture,
    typename Clock,
    typename = std::enable_if_t<
        !std::is_lvalue_reference_v<RpcFuture> &&
        !std::is_base_of_v<internal::ReaderBase, std::decay_t<RpcFuture>> &&
        !std::is_base_of_v<internal::WriterBase, std::decay_t<RpcFuture>>>>
auto WithTimeout(RpcFuture&& future,
                 async2::TimeProvider<Clock>& time_provider,
                 typename Clock::duration timeout) {
  using T = typename std::decay_t<RpcFuture>::value_type;
  static_assert(
      std::is_constructible_v<T, RpcStatus>,
      "WithTimeout() can only be used on futures returned by RPC APIs.");
  return async2::CreateFutureWithTimeout<T>(
      std::forward<RpcFuture>(future),
      time_provider.WaitFor(timeout),
      internal::DeadlineExceededResolution<T>());
}

/// Like `WithTimeout(future, time_provider, timeout)`, but measures `timeout`
/// with the system clock.
///
/// The timeout countdown starts immediately when `WithTimeout()` is called, not
/// on the first `Pend()`.
///
/// @param[in] future An rvalue RPC future whose `value_type` is constructible
///   from `RpcStatus`.
/// @param[in] timeout Maximum duration to wait before resolving to
///   `kDeadlineExceeded`.
/// @returns A future with the same `value_type` as `future` that resolves to
///   `kDeadlineExceeded` if `timeout` expires first.
template <typename RpcFuture,
          typename = std::enable_if_t<!std::is_lvalue_reference_v<RpcFuture>>>
auto WithTimeout(RpcFuture&& future, chrono::SystemClock::duration timeout) {
  return WithTimeout(std::forward<RpcFuture>(future),
                     async2::GetSystemTimeProvider(),
                     timeout);
}

/// The type `WithTimeout()` returns for an `RpcFuture` when the timeout is
/// measured with a `TimeProvider<SystemClock>`. Use it to name a future that a
/// `TimeoutReader` or `TimeoutWriter` returns, for example to store one in a
/// class.
template <typename RpcFuture>
using TimeoutFuture = async2::FutureWithTimeout<
    typename RpcFuture::value_type,
    RpcFuture,
    async2::TimeFuture<chrono::SystemClock>,
    internal::DeadlineExceededResolution<typename RpcFuture::value_type>>;

/// @endsubmodule

/// @submodule{pw_rpc2,readers_writers}

/// A `Reader` whose reads time out.
///
/// Owns a `Reader` and applies the same timeout to every `Read()`. Make one
/// with `WithTimeout(std::move(reader), timeout)`.
///
/// A read that times out resolves to `kDeadlineExceeded`. Only that read is
/// given up: the call is not cancelled, and `Read()` can be called again. To
/// end the call instead, call `Cancel()` or, on a client, destroy the
/// `TimeoutReader`. On a server, destroying it stops reading but does not
/// cancel the call, as with a `Reader`.
template <typename Message = ConstBuf>
class TimeoutReader {
 public:
  /// The future that `Read()` returns.
  using ReadFuture = TimeoutFuture<rpc2::ReadFuture<Message>>;

  /// Constructs a `TimeoutReader` with no call, like an empty `Reader`.
  constexpr TimeoutReader() = default;

  /// Wraps `reader` so that each read times out after `timeout`, measured by
  /// `time_provider`.
  ///
  /// `time_provider` is stored by non-owning pointer and must outlive this
  /// `TimeoutReader` and any `ReadFuture` it produces.
  ///
  /// @param[in] reader The `Reader` to take ownership of.
  /// @param[in] time_provider Clock source used to measure `timeout`. Must
  ///   outlive this `TimeoutReader` and any `ReadFuture` it produces.
  /// @param[in] timeout Maximum duration to wait for each `Read()`.
  TimeoutReader(Reader<Message>&& reader,
                async2::TimeProvider<chrono::SystemClock>& time_provider,
                chrono::SystemClock::duration timeout)
      : timeout_(timeout),
        reader_(std::move(reader)),
        time_provider_(&time_provider) {}

  /// Like `Reader::Read()`, but the returned future resolves to
  /// `kDeadlineExceeded` if no message has arrived within `timeout()`. The
  /// timeout starts when `Read()` is called.
  ///
  /// As with `Reader::Read()`, an empty `TimeoutReader` returns an empty
  /// future, which is not pendable. No timeout is started for it.
  ///
  /// @returns A `ReadFuture` resolving to the next message or an `RpcStatus`.
  [[nodiscard]] ReadFuture Read() { return Read(timeout_); }

  /// Like `Read()`, but uses `timeout` for this read only instead of
  /// `timeout()`, without changing the wrapper's default or `time_provider`.
  ///
  /// @param[in] timeout Maximum duration to wait for this read.
  /// @returns A `ReadFuture` resolving to the next message or an `RpcStatus`.
  [[nodiscard]] ReadFuture Read(chrono::SystemClock::duration timeout) {
    rpc2::ReadFuture<Message> read = reader_.Read();
    if (!read.is_pendable()) {
      return ReadFuture();
    }
    using Resolution = internal::DeadlineExceededResolution<
        typename rpc2::ReadFuture<Message>::value_type>;
    return ReadFuture(
        std::in_place,
        [&]() -> rpc2::ReadFuture<Message> { return std::move(read); },
        [&]() -> async2::TimeFuture<chrono::SystemClock> {
          return time_provider().WaitFor(timeout);
        },
        [] { return Resolution(); });
  }

  /// Cancels the call. See `Reader::Cancel()`.
  void Cancel() { reader_.Cancel(); }

  /// @returns The timeout applied to each read started from now on.
  [[nodiscard]] chrono::SystemClock::duration timeout() const {
    return timeout_;
  }

  /// Sets the timeout applied to each read started from now on.
  ///
  /// @param[in] timeout New per-read timeout duration.
  void set_timeout(chrono::SystemClock::duration timeout) {
    timeout_ = timeout;
  }

  /// @returns The wrapped `Reader`. Reads started on it directly have no
  ///   timeout.
  [[nodiscard]] Reader<Message>& reader() { return reader_; }

  /// @returns Const view of the wrapped `Reader`.
  [[nodiscard]] const Reader<Message>& reader() const { return reader_; }

  /// Extracts the wrapped `Reader`, leaving this `TimeoutReader` empty.
  ///
  /// @returns The underlying `Reader`.
  [[nodiscard]] Reader<Message> Take() && { return std::move(reader_); }

 private:
  async2::TimeProvider<chrono::SystemClock>& time_provider() const {
    return time_provider_ != nullptr ? *time_provider_
                                     : async2::GetSystemTimeProvider();
  }

  // The duration comes first so that, where it is wider than a pointer, no
  // padding is needed.
  chrono::SystemClock::duration timeout_{};
  Reader<Message> reader_;
  async2::TimeProvider<chrono::SystemClock>* time_provider_ = nullptr;
};

/// A `Writer` whose writes time out.
///
/// Owns a `Writer` and applies the same timeout to every write and to
/// `Finish()`. Make one with `WithTimeout(std::move(writer), timeout)`.
///
/// A write or `Finish()` that times out resolves to `kDeadlineExceeded`.
/// Nothing was sent, the call is still open, and the `TimeoutWriter` can be
/// used again.
///
/// As with a `Writer`, a write or `Finish()` through a `TimeoutWriter` that is
/// closed or empty resolves to `kWriteClosed`, or to the status the call ended
/// with. No timeout is started for it.
template <typename Message>
class TimeoutWriter {
 public:
  /// The future that `Write()` returns.
  using WriteFuture = TimeoutFuture<rpc2::WriteFuture<Message>>;
  /// The future that `WriteCopy()` returns.
  using WriteCopyFuture = TimeoutFuture<rpc2::WriteFuture<ConstBuf>>;
  /// The future that `ReserveWrite()` returns.
  using ReserveWriteFuture = TimeoutFuture<rpc2::ReserveWriteFuture>;
  /// The future that `Finish()` returns.
  using FinishFuture = TimeoutFuture<rpc2::WriteFuture<>>;

  /// Constructs a `TimeoutWriter` with no call, like an empty `Writer`.
  constexpr TimeoutWriter() = default;

  /// Wraps `writer` so that each write and `Finish()` times out after
  /// `timeout`, measured by `time_provider`.
  ///
  /// `time_provider` is stored by non-owning pointer and must outlive this
  /// `TimeoutWriter` and any futures it produces.
  ///
  /// @param[in] writer The `Writer` to take ownership of.
  /// @param[in] time_provider Clock source used to measure `timeout`. Must
  ///   outlive this `TimeoutWriter` and any futures it produces.
  /// @param[in] timeout Maximum duration to wait for each write or `Finish()`.
  TimeoutWriter(Writer<Message>&& writer,
                async2::TimeProvider<chrono::SystemClock>& time_provider,
                chrono::SystemClock::duration timeout)
      : timeout_(timeout),
        writer_(std::move(writer)),
        time_provider_(&time_provider) {}

  /// Like `Writer::Write(const Message&)`, but the returned future resolves to
  /// `kDeadlineExceeded` if the message could not be sent within `timeout()`.
  /// The timeout starts when `Write()` is called.
  ///
  /// @param[in] message Message to copy and send.
  /// @returns A `WriteFuture` resolving to the send status.
  template <typename M = Message,
            typename = internal::EnableIfCopyableMessage<M>>
  [[nodiscard]] WriteFuture Write(const Message& message) {
    return Write(message, timeout_);
  }

  /// Like `Write(const Message&)`, but uses `timeout` for this write only.
  ///
  /// @param[in] message Message to copy and send.
  /// @param[in] timeout Maximum duration to wait for this write.
  /// @returns A `WriteFuture` resolving to the send status.
  template <typename M = Message,
            typename = internal::EnableIfCopyableMessage<M>>
  [[nodiscard]] WriteFuture Write(const Message& message,
                                  chrono::SystemClock::duration timeout) {
    return StartWithTimeout([&] { return writer_.Write(message); }, timeout);
  }

  /// Like `Writer::Write(Message&&)`, with a timeout.
  ///
  /// @param[in] message Message to move and send.
  /// @returns A `WriteFuture` resolving to the send status.
  template <typename M = Message,
            typename = std::enable_if_t<!std::is_same_v<M, ConstBuf>>>
  [[nodiscard]] WriteFuture Write(Message&& message) {
    return Write(std::move(message), timeout_);
  }

  /// Like `Write(Message&&)`, but uses `timeout` for this write only.
  ///
  /// @param[in] message Message to move and send.
  /// @param[in] timeout Maximum duration to wait for this write.
  /// @returns A `WriteFuture` resolving to the send status.
  template <typename M = Message,
            typename = std::enable_if_t<!std::is_same_v<M, ConstBuf>>>
  [[nodiscard]] WriteFuture Write(Message&& message,
                                  chrono::SystemClock::duration timeout) {
    return StartWithTimeout([&] { return writer_.Write(std::move(message)); },
                            timeout);
  }

  /// Like `Writer::WriteCopy()`, with a timeout.
  ///
  /// @param[in] message Encoded message buffer to copy and send.
  /// @returns A `WriteCopyFuture` resolving to the send status.
  [[nodiscard]] WriteCopyFuture WriteCopy(ConstBuf&& message) {
    return WriteCopy(std::move(message), timeout_);
  }

  /// Like `WriteCopy(ConstBuf&&)`, but uses `timeout` for this write only.
  ///
  /// @param[in] message Encoded message buffer to copy and send.
  /// @param[in] timeout Maximum duration to wait for this write.
  /// @returns A `WriteCopyFuture` resolving to the send status.
  [[nodiscard]] WriteCopyFuture WriteCopy(
      ConstBuf&& message, chrono::SystemClock::duration timeout) {
    return StartWithTimeout(
        [&] { return writer_.WriteCopy(std::move(message)); }, timeout);
  }

  /// Like `Writer::ReserveWrite()`, but the returned future resolves to
  /// `kDeadlineExceeded` if no buffer could be reserved within `timeout()`.
  /// The timeout does not limit how long a `WriteReservation` is held.
  ///
  /// @param[in] max_message_size Maximum encoded message size in bytes.
  /// @returns A `ReserveWriteFuture` resolving to a `WriteReservation` or
  ///   `RpcStatus`.
  [[nodiscard]] ReserveWriteFuture ReserveWrite(size_t max_message_size) {
    return ReserveWrite(max_message_size, timeout_);
  }

  /// Like `ReserveWrite(size_t)`, but uses `timeout` for this reservation only.
  ///
  /// @param[in] max_message_size Maximum encoded message size in bytes.
  /// @param[in] timeout Maximum duration to wait for this reservation.
  /// @returns A `ReserveWriteFuture` resolving to a `WriteReservation` or
  ///   `RpcStatus`.
  [[nodiscard]] ReserveWriteFuture ReserveWrite(
      size_t max_message_size, chrono::SystemClock::duration timeout) {
    return StartWithTimeout(
        [&] { return writer_.ReserveWrite(max_message_size); }, timeout);
  }

  /// Like `Writer::Finish()`, with a timeout. If it times out, the stream is
  /// not finished, and the `TimeoutWriter` is open again.
  ///
  /// @returns A `FinishFuture` resolving to the finish status.
  [[nodiscard]] FinishFuture Finish() { return Finish(timeout_); }

  /// Like `Finish()`, but uses `timeout` for this call only.
  ///
  /// @param[in] timeout Maximum duration to wait for finishing the stream.
  /// @returns A `FinishFuture` resolving to the finish status.
  [[nodiscard]] FinishFuture Finish(chrono::SystemClock::duration timeout) {
    return StartWithTimeout([&] { return writer_.Finish(); }, timeout);
  }

  /// See `Writer::is_closed()`.
  ///
  /// @returns `true` if the writer is closed or empty.
  [[nodiscard]] bool is_closed() const { return writer_.is_closed(); }

  /// See `Writer::max_write_size_bytes()`.
  ///
  /// @returns Maximum payload size in bytes for a single write.
  [[nodiscard]] size_t max_write_size_bytes() const {
    return writer_.max_write_size_bytes();
  }

  /// Cancels the call. See `Writer::Cancel()`.
  void Cancel() { writer_.Cancel(); }

  /// @returns The timeout applied to each write started from now on.
  [[nodiscard]] chrono::SystemClock::duration timeout() const {
    return timeout_;
  }

  /// Sets the timeout applied to each write started from now on.
  ///
  /// @param[in] timeout New per-write timeout duration.
  void set_timeout(chrono::SystemClock::duration timeout) {
    timeout_ = timeout;
  }

  /// @returns The wrapped `Writer`. Writes started on it directly have no
  ///   timeout.
  [[nodiscard]] Writer<Message>& writer() { return writer_; }

  /// @returns Const view of the wrapped `Writer`.
  [[nodiscard]] const Writer<Message>& writer() const { return writer_; }

  /// Extracts the wrapped `Writer`, leaving this `TimeoutWriter` empty.
  ///
  /// @returns The underlying `Writer`.
  [[nodiscard]] Writer<Message> Take() && { return std::move(writer_); }

 private:
  // Starts a write with `start_write`, which returns the `Writer`'s future,
  // and gives that future a timeout.
  //
  // A write through a closed or empty `Writer` fails the first time it is
  // polled. It never waits, so its timeout is left empty instead of started,
  // and is never polled. Whether the writer is closed is checked before the
  // write starts, because starting `Finish()` closes the writer.
  template <typename StartWrite>
  auto StartWithTimeout(StartWrite&& start_write,
                        chrono::SystemClock::duration timeout) {
    using RpcFuture = std::invoke_result_t<StartWrite>;
    using Timer = async2::TimeFuture<chrono::SystemClock>;
    using Resolution =
        internal::DeadlineExceededResolution<typename RpcFuture::value_type>;
    // TODO: b/596046408 - Remove once `TimeFuture` registers lazily on first
    // `Pend()`.
    const bool closed = writer_.is_closed();
    return TimeoutFuture<RpcFuture>(
        std::in_place,
        std::forward<StartWrite>(start_write),
        [&]() -> Timer {
          return closed ? Timer() : time_provider().WaitFor(timeout);
        },
        [] { return Resolution(); });
  }

  async2::TimeProvider<chrono::SystemClock>& time_provider() const {
    return time_provider_ != nullptr ? *time_provider_
                                     : async2::GetSystemTimeProvider();
  }

  // The duration comes first so that, where it is wider than a pointer, no
  // padding is needed.
  chrono::SystemClock::duration timeout_{};
  Writer<Message> writer_;
  async2::TimeProvider<chrono::SystemClock>* time_provider_ = nullptr;
};

/// Wraps a `Reader` so that each read times out after `timeout`, as measured
/// by `time_provider`. See `TimeoutReader`.
///
/// Pass the reader as an rvalue, for example
/// `WithTimeout(std::move(call.reader()), time_provider, timeout)`.
/// `time_provider` is stored by non-owning pointer and must outlive the
/// returned `TimeoutReader` and any futures it produces.
///
/// Stream timeouts always use `pw::chrono::SystemClock`. The generic future
/// overload excludes `Reader` and `Writer` so passing a `TimeProvider` for
/// another clock is rejected directly rather than matching the future overload.
///
/// @param[in] reader The `Reader` to wrap.
/// @param[in] time_provider Clock source used to measure `timeout`. Must
///   outlive the returned `TimeoutReader` and any futures it produces.
/// @param[in] timeout Maximum duration to wait for each `Read()`.
/// @returns A `TimeoutReader` owning `reader`.
template <typename Message>
[[nodiscard]] TimeoutReader<Message> WithTimeout(
    Reader<Message>&& reader,
    async2::TimeProvider<chrono::SystemClock>& time_provider,
    chrono::SystemClock::duration timeout) {
  return TimeoutReader<Message>(std::move(reader), time_provider, timeout);
}

/// Like `WithTimeout(reader, time_provider, timeout)`, but measures `timeout`
/// with the system clock.
///
/// @param[in] reader The `Reader` to wrap.
/// @param[in] timeout Maximum duration to wait for each `Read()`.
/// @returns A `TimeoutReader` owning `reader`.
template <typename Message>
[[nodiscard]] TimeoutReader<Message> WithTimeout(
    Reader<Message>&& reader, chrono::SystemClock::duration timeout) {
  return WithTimeout(
      std::move(reader), async2::GetSystemTimeProvider(), timeout);
}

/// Wraps a `Writer` so that each write and `Finish()` times out after
/// `timeout`, as measured by `time_provider`. See `TimeoutWriter`.
///
/// Pass the writer as an rvalue, for example
/// `WithTimeout(std::move(call.writer()), time_provider, timeout)`.
/// `time_provider` is stored by non-owning pointer and must outlive the
/// returned `TimeoutWriter` and any futures it produces.
///
/// @param[in] writer The `Writer` to wrap.
/// @param[in] time_provider Clock source used to measure `timeout`. Must
///   outlive the returned `TimeoutWriter` and any futures it produces.
/// @param[in] timeout Maximum duration to wait for each write or `Finish()`.
/// @returns A `TimeoutWriter` owning `writer`.
template <typename Message>
[[nodiscard]] TimeoutWriter<Message> WithTimeout(
    Writer<Message>&& writer,
    async2::TimeProvider<chrono::SystemClock>& time_provider,
    chrono::SystemClock::duration timeout) {
  return TimeoutWriter<Message>(std::move(writer), time_provider, timeout);
}

/// Like `WithTimeout(writer, time_provider, timeout)`, but measures `timeout`
/// with the system clock.
///
/// @param[in] writer The `Writer` to wrap.
/// @param[in] timeout Maximum duration to wait for each write or `Finish()`.
/// @returns A `TimeoutWriter` owning `writer`.
template <typename Message>
[[nodiscard]] TimeoutWriter<Message> WithTimeout(
    Writer<Message>&& writer, chrono::SystemClock::duration timeout) {
  return WithTimeout(
      std::move(writer), async2::GetSystemTimeProvider(), timeout);
}

/// @endsubmodule

}  // namespace pw::rpc2
