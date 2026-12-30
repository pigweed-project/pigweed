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
#include <optional>
#include <type_traits>
#include <utility>

#include "pw_async2/future_timeout.h"
#include "pw_async2/poll.h"
#include "pw_async2/system_time_provider.h"
#include "pw_async2/time_provider.h"
#include "pw_async2/try.h"
#include "pw_buf/buf.h"
#include "pw_chrono/system_clock.h"
#include "pw_rpc2/internal/serialize.h"
#include "pw_rpc2/reader.h"
#include "pw_rpc2/service_client.h"
#include "pw_rpc2/status.h"
#include "pw_rpc2/write_reservation.h"
#include "pw_rpc2/writer.h"

namespace pw::rpc2 {
namespace internal {

class GeneratedServiceClient;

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
        !std::is_base_of_v<internal::WriterBase, std::decay_t<RpcFuture>> &&
        !std::is_base_of_v<internal::GeneratedServiceClient,
                           std::decay_t<RpcFuture>>>>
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
          typename = std::enable_if_t<
              !std::is_lvalue_reference_v<RpcFuture> &&
              !std::is_base_of_v<internal::GeneratedServiceClient,
                                 std::decay_t<RpcFuture>>>>
auto WithTimeout(RpcFuture&& future, chrono::SystemClock::duration timeout) {
  return WithTimeout(std::forward<RpcFuture>(future),
                     async2::GetSystemTimeProvider(),
                     timeout);
}

/// The type `WithTimeout()` returns for an `RpcFuture` when the timeout is
/// measured with a `TimeProvider<SystemClock>`. Use it to name a timed future,
/// for example to store one in a class.
template <typename RpcFuture>
using TimeoutFuture = async2::FutureWithTimeout<
    typename RpcFuture::value_type,
    RpcFuture,
    async2::TimeFuture<chrono::SystemClock>,
    internal::DeadlineExceededResolution<typename RpcFuture::value_type>>;

/// Future wrapping an RPC future with an optional `SystemClock` timeout.
///
/// When a timeout duration is present, the timer starts immediately on
/// construction and resolves the future to `kDeadlineExceeded` if it expires
/// before completion. When the timeout is `std::nullopt`, no timer is started
/// and the inner future is polled directly.
template <typename RpcFuture>
class [[nodiscard]] OptionalTimeoutFuture {
 public:
  using value_type = typename RpcFuture::value_type;
  static_assert(
      std::is_constructible_v<value_type, RpcStatus>,
      "OptionalTimeoutFuture can only wrap futures returned by RPC APIs.");

  /// Constructs an empty, non-pendable `OptionalTimeoutFuture`.
  constexpr OptionalTimeoutFuture() = default;

  OptionalTimeoutFuture(const OptionalTimeoutFuture&) = delete;
  OptionalTimeoutFuture& operator=(const OptionalTimeoutFuture&) = delete;

  OptionalTimeoutFuture(OptionalTimeoutFuture&& other) noexcept(
      std::is_nothrow_move_constructible_v<RpcFuture> &&
      std::is_nothrow_move_constructible_v<
          async2::TimeFuture<chrono::SystemClock>>)
      : future_(std::move(other.future_)),
        timer_(std::move(other.timer_)),
        state_(std::exchange(other.state_, State::kEmpty)) {}

  OptionalTimeoutFuture& operator=(OptionalTimeoutFuture&& other) noexcept(
      std::is_nothrow_move_assignable_v<RpcFuture> &&
      std::is_nothrow_move_assignable_v<
          async2::TimeFuture<chrono::SystemClock>>) {
    if (this != &other) {
      future_ = std::move(other.future_);
      timer_ = std::move(other.timer_);
      state_ = std::exchange(other.state_, State::kEmpty);
    }
    return *this;
  }

  ~OptionalTimeoutFuture() = default;

  /// Wraps `future` without starting a timer.
  ///
  /// @param[in] future The underlying RPC future to wrap.
  explicit OptionalTimeoutFuture(RpcFuture&& future)
      : future_(std::move(future)),
        state_(future_.is_pendable() ? State::kPending : State::kEmpty) {}

  /// Wraps `future` with an optional `timeout` measured by `time_provider`.
  ///
  /// @param[in] future The underlying RPC future to wrap.
  /// @param[in] time_provider Clock source used to measure `timeout`. Must
  ///   outlive this future while `timeout` is active.
  /// @param[in] timeout Maximum duration to wait, or `std::nullopt` for no
  ///   timeout.
  OptionalTimeoutFuture(
      RpcFuture&& future,
      async2::TimeProvider<chrono::SystemClock>& time_provider,
      std::optional<chrono::SystemClock::duration> timeout)
      : future_(std::move(future)),
        state_(future_.is_pendable() ? State::kPending : State::kEmpty) {
    if (state_ == State::kPending && timeout.has_value()) {
      EmplaceTimer(time_provider, *timeout);
    }
  }

  /// Constructs the underlying future and optional timer in place via
  /// `make_future`, avoiding temporary moves of both the future and timer.
  ///
  /// @param[in] make_future Callable returning `RpcFuture` by value.
  /// @param[in] time_provider Clock source used to measure `timeout`. Must
  ///   outlive this future while `timeout` is active.
  /// @param[in] timeout Maximum duration to wait, or `std::nullopt` for no
  ///   timeout.
  template <typename FutureFn,
            typename = std::enable_if_t<
                std::is_same_v<std::invoke_result_t<FutureFn&&>, RpcFuture>>>
  explicit OptionalTimeoutFuture(
      std::in_place_t,
      FutureFn&& make_future,
      async2::TimeProvider<chrono::SystemClock>& time_provider,
      std::optional<chrono::SystemClock::duration> timeout)
      : future_(std::forward<FutureFn>(make_future)()),
        state_(future_.is_pendable() ? State::kPending : State::kEmpty) {
    if (state_ == State::kPending && timeout.has_value()) {
      EmplaceTimer(time_provider, *timeout);
    }
  }

  /// @returns `true` if this future can be polled.
  [[nodiscard]] constexpr bool is_pendable() const {
    return state_ == State::kPending;
  }

  /// @returns `true` if this future has completed.
  [[nodiscard]] constexpr bool is_complete() const {
    return state_ == State::kComplete;
  }

  /// Cancels the wrapped RPC future if it is still pending and supports
  /// `Cancel()` (such as `UnaryFuture` or `ResponseFuture`). No-op if empty or
  /// already complete.
  template <typename F = RpcFuture,
            typename = std::void_t<decltype(std::declval<F&>().Cancel())>>
  void Cancel() {
    if (state_ == State::kPending) {
      future_.Cancel();
    }
  }

  /// Polls the underlying future and, if active, the timeout timer.
  ///
  /// @pre `is_pendable()` is `true`.
  /// @param[in] cx Async2 execution context for waking when progress occurs.
  /// @returns `Ready` with the inner result or `RpcStatus::DeadlineExceeded()`,
  ///   or `Pending` if still waiting.
  [[nodiscard]] async2::Poll<value_type> Pend(async2::Context& cx) {
    PW_ASSERT(is_pendable());
    async2::Poll<value_type> result = future_.Pend(cx);
    if (result.IsReady()) {
      timer_.reset();
      state_ = State::kComplete;
      return async2::Ready<value_type>(std::in_place,
                                       std::move(result).value());
    }
    if (timer_.has_value() && timer_->Pend(cx).IsReady()) {
      future_ = RpcFuture();
      timer_.reset();
      state_ = State::kComplete;
      return async2::Ready<value_type>(std::in_place,
                                       RpcStatus::DeadlineExceeded());
    }
    return async2::Pending();
  }

 private:
  // Uses C++17 guaranteed copy elision so `std::optional::emplace` constructs
  // the `TimeFuture` directly in place without moving it under `time_lock()`.
  struct TimerFactory {
    async2::TimeProvider<chrono::SystemClock>& provider;
    chrono::SystemClock::duration timeout;

    operator async2::TimeFuture<chrono::SystemClock>() const {
      return provider.WaitFor(timeout);
    }
  };

  void EmplaceTimer(async2::TimeProvider<chrono::SystemClock>& time_provider,
                    chrono::SystemClock::duration timeout) {
    timer_.emplace(TimerFactory{time_provider, timeout});
  }

  enum class State : uint8_t { kEmpty, kPending, kComplete };

  RpcFuture future_;
  std::optional<async2::TimeFuture<chrono::SystemClock>> timer_;
  State state_ = State::kEmpty;
};
/// @endsubmodule

namespace internal {

template <typename RpcFuture>
OptionalTimeoutFuture<std::decay_t<RpcFuture>> WithOptionalTimeout(
    RpcFuture&& future,
    async2::TimeProvider<chrono::SystemClock>& time_provider,
    std::optional<chrono::SystemClock::duration> timeout) {
  return OptionalTimeoutFuture<std::decay_t<RpcFuture>>(
      std::forward<RpcFuture>(future), time_provider, timeout);
}

// Adapts an `OptionalTimeoutFuture<InnerFuture>` by transforming its ready
// `RpcResult` value (e.g. wrapping `Reader` into `TimeoutReader`).
template <typename InnerFuture, typename Transform>
class [[nodiscard]] TransformedTimeoutFuture {
 public:
  using InnerValue = typename InnerFuture::value_type;
  using value_type = std::invoke_result_t<const Transform&, InnerValue&&>;

  constexpr TransformedTimeoutFuture() = default;

  TransformedTimeoutFuture(OptionalTimeoutFuture<InnerFuture>&& future,
                           Transform transform)
      : future_(std::move(future)), transform_(std::move(transform)) {}

  // Constructs `OptionalTimeoutFuture<InnerFuture>` (and its optional timer)
  // in place so the `TimeFuture` is never moved after starting.
  TransformedTimeoutFuture(
      std::in_place_t,
      InnerFuture&& future,
      async2::TimeProvider<chrono::SystemClock>& time_provider,
      std::optional<chrono::SystemClock::duration> timeout,
      Transform transform)
      : future_(std::move(future), time_provider, timeout),
        transform_(std::move(transform)) {}

  [[nodiscard]] constexpr bool is_pendable() const {
    return future_.is_pendable();
  }

  [[nodiscard]] constexpr bool is_complete() const {
    return future_.is_complete();
  }

  [[nodiscard]] async2::Poll<value_type> Pend(async2::Context& cx) {
    PW_TRY_READY_ASSIGN(InnerValue result, future_.Pend(cx));
    return async2::Ready(transform_(std::move(result)));
  }

 private:
  OptionalTimeoutFuture<InnerFuture> future_;
  Transform transform_{};
};

}  // namespace internal

/// @submodule{pw_rpc2,readers_writers}

/// A `Reader` whose reads time out.
///
/// Owns a `Reader` and applies the same optional timeout to every `Read()`.
/// Make one with `WithTimeout(std::move(reader), timeout)` or via a
/// `TimeoutClient`.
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
  using ReadFuture = OptionalTimeoutFuture<rpc2::ReadFuture<Message>>;

  /// Constructs a `TimeoutReader` with no call, like an empty `Reader`.
  constexpr TimeoutReader() = default;

  /// Wraps `reader` so that each read times out after `timeout` (if set),
  /// measured by `time_provider`.
  ///
  /// `time_provider` is stored by non-owning pointer and must outlive this
  /// `TimeoutReader` and any `ReadFuture` it produces.
  ///
  /// @param[in] reader The `Reader` to take ownership of.
  /// @param[in] time_provider Clock source used to measure `timeout`. Must
  ///   outlive this `TimeoutReader` and any `ReadFuture` it produces.
  /// @param[in] timeout Maximum duration to wait for each `Read()`, or
  ///   `std::nullopt` for no timeout.
  TimeoutReader(Reader<Message>&& reader,
                async2::TimeProvider<chrono::SystemClock>& time_provider,
                std::optional<chrono::SystemClock::duration> timeout)
      : timeout_(timeout),
        reader_(std::move(reader)),
        time_provider_(&time_provider) {}

  /// Like `Reader::Read()`, but the returned future resolves to
  /// `kDeadlineExceeded` if no message has arrived within `timeout()`. The
  /// timeout starts when `Read()` is called. If `timeout()` is `std::nullopt`,
  /// no timeout is started.
  ///
  /// As with `Reader::Read()`, an empty `TimeoutReader` returns an empty
  /// future, which is not pendable. No timeout is started for it.
  ///
  /// @returns A `ReadFuture` resolving to the next message or an `RpcStatus`.
  [[nodiscard]] ReadFuture Read() { return ReadWithTimeout(timeout_); }

  /// Like `Read()`, but uses `timeout` for this read only instead of
  /// `timeout()`, without changing the wrapper's default or `time_provider`.
  /// Pass `std::nullopt` to disable the timeout for this read.
  ///
  /// @param[in] timeout Maximum duration to wait for this read, or
  ///   `std::nullopt` for no timeout.
  /// @returns A `ReadFuture` resolving to the next message or an `RpcStatus`.
  [[nodiscard]] ReadFuture Read(
      std::optional<chrono::SystemClock::duration> timeout) {
    return ReadWithTimeout(timeout);
  }

  /// Cancels the call. See `Reader::Cancel()`.
  void Cancel() { reader_.Cancel(); }

  /// @returns The timeout applied to each read started from now on, or
  ///   `std::nullopt` if reads do not time out.
  [[nodiscard]] std::optional<chrono::SystemClock::duration> timeout() const {
    return timeout_;
  }

  /// Sets the timeout applied to each read started from now on.
  ///
  /// @param[in] timeout New per-read timeout duration, or `std::nullopt` for
  ///   no timeout.
  void set_timeout(std::optional<chrono::SystemClock::duration> timeout) {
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
  ReadFuture ReadWithTimeout(
      std::optional<chrono::SystemClock::duration> timeout) {
    rpc2::ReadFuture<Message> read = reader_.Read();
    if (!read.is_pendable()) {
      return ReadFuture();
    }
    return ReadFuture(
        std::in_place,
        [&]() -> rpc2::ReadFuture<Message> { return std::move(read); },
        time_provider(),
        timeout);
  }

  async2::TimeProvider<chrono::SystemClock>& time_provider() const {
    return time_provider_ != nullptr ? *time_provider_
                                     : async2::GetSystemTimeProvider();
  }

  std::optional<chrono::SystemClock::duration> timeout_;
  Reader<Message> reader_;
  async2::TimeProvider<chrono::SystemClock>* time_provider_ = nullptr;
};

/// A `Writer` whose writes time out.
///
/// Owns a `Writer` and applies the same optional timeout to every write and to
/// `Finish()`. Make one with `WithTimeout(std::move(writer), timeout)` or via a
/// `TimeoutClient`.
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
  using WriteFuture = OptionalTimeoutFuture<rpc2::WriteFuture<Message>>;
  /// The future that `WriteCopy()` returns.
  using WriteCopyFuture = OptionalTimeoutFuture<rpc2::WriteFuture<ConstBuf>>;
  /// The future that `ReserveWrite()` returns.
  using ReserveWriteFuture = OptionalTimeoutFuture<rpc2::ReserveWriteFuture>;
  /// The future that `Finish()` returns.
  using FinishFuture = OptionalTimeoutFuture<rpc2::WriteFuture<>>;

  /// Constructs a `TimeoutWriter` with no call, like an empty `Writer`.
  constexpr TimeoutWriter() = default;

  /// Wraps `writer` so that each write and `Finish()` times out after
  /// `timeout` (if set), measured by `time_provider`.
  ///
  /// `time_provider` is stored by non-owning pointer and must outlive this
  /// `TimeoutWriter` and any futures it produces.
  ///
  /// @param[in] writer The `Writer` to take ownership of.
  /// @param[in] time_provider Clock source used to measure `timeout`. Must
  ///   outlive this `TimeoutWriter` and any futures it produces.
  /// @param[in] timeout Maximum duration to wait for each write or `Finish()`,
  ///   or `std::nullopt` for no timeout.
  TimeoutWriter(Writer<Message>&& writer,
                async2::TimeProvider<chrono::SystemClock>& time_provider,
                std::optional<chrono::SystemClock::duration> timeout)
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
    return StartWithTimeout([&] { return writer_.Write(message); }, timeout_);
  }

  /// Like `Write(const Message&)`, but uses `timeout` for this write only.
  /// Pass `std::nullopt` to disable the timeout for this write.
  ///
  /// @param[in] message Message to copy and send.
  /// @param[in] timeout Maximum duration to wait for this write, or
  ///   `std::nullopt` for no timeout.
  /// @returns A `WriteFuture` resolving to the send status.
  template <typename M = Message,
            typename = internal::EnableIfCopyableMessage<M>>
  [[nodiscard]] WriteFuture Write(
      const Message& message,
      std::optional<chrono::SystemClock::duration> timeout) {
    return StartWithTimeout([&] { return writer_.Write(message); }, timeout);
  }

  /// Like `Writer::Write(Message&&)`, with a timeout.
  ///
  /// @param[in] message Message to move and send.
  /// @returns A `WriteFuture` resolving to the send status.
  template <typename M = Message,
            typename = std::enable_if_t<!std::is_same_v<M, ConstBuf>>>
  [[nodiscard]] WriteFuture Write(Message&& message) {
    return StartWithTimeout([&] { return writer_.Write(std::move(message)); },
                            timeout_);
  }

  /// Like `Write(Message&&)`, but uses `timeout` for this write only. Pass
  /// `std::nullopt` to disable the timeout for this write.
  ///
  /// @param[in] message Message to move and send.
  /// @param[in] timeout Maximum duration to wait for this write, or
  ///   `std::nullopt` for no timeout.
  /// @returns A `WriteFuture` resolving to the send status.
  template <typename M = Message,
            typename = std::enable_if_t<!std::is_same_v<M, ConstBuf>>>
  [[nodiscard]] WriteFuture Write(
      Message&& message, std::optional<chrono::SystemClock::duration> timeout) {
    return StartWithTimeout([&] { return writer_.Write(std::move(message)); },
                            timeout);
  }

  /// Like `Writer::WriteCopy()`, with a timeout.
  ///
  /// @param[in] message Encoded message buffer to copy and send.
  /// @returns A `WriteCopyFuture` resolving to the send status.
  [[nodiscard]] WriteCopyFuture WriteCopy(ConstBuf&& message) {
    return StartWithTimeout(
        [&] { return writer_.WriteCopy(std::move(message)); }, timeout_);
  }

  /// Like `WriteCopy(ConstBuf&&)`, but uses `timeout` for this write only. Pass
  /// `std::nullopt` to disable the timeout for this write.
  ///
  /// @param[in] message Encoded message buffer to copy and send.
  /// @param[in] timeout Maximum duration to wait for this write, or
  ///   `std::nullopt` for no timeout.
  /// @returns A `WriteCopyFuture` resolving to the send status.
  [[nodiscard]] WriteCopyFuture WriteCopy(
      ConstBuf&& message,
      std::optional<chrono::SystemClock::duration> timeout) {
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
    return StartWithTimeout(
        [&] { return writer_.ReserveWrite(max_message_size); }, timeout_);
  }

  /// Like `ReserveWrite(size_t)`, but uses `timeout` for this reservation only.
  /// Pass `std::nullopt` to disable the timeout for this reservation.
  ///
  /// @param[in] max_message_size Maximum encoded message size in bytes.
  /// @param[in] timeout Maximum duration to wait for this reservation, or
  ///   `std::nullopt` for no timeout.
  /// @returns A `ReserveWriteFuture` resolving to a `WriteReservation` or
  ///   `RpcStatus`.
  [[nodiscard]] ReserveWriteFuture ReserveWrite(
      size_t max_message_size,
      std::optional<chrono::SystemClock::duration> timeout) {
    return StartWithTimeout(
        [&] { return writer_.ReserveWrite(max_message_size); }, timeout);
  }

  /// Like `Writer::Finish()`, with a timeout. If it times out, the stream is
  /// not finished, and the `TimeoutWriter` is open again.
  ///
  /// @returns A `FinishFuture` resolving to the finish status.
  [[nodiscard]] FinishFuture Finish() {
    return StartWithTimeout([&] { return writer_.Finish(); }, timeout_);
  }

  /// Like `Finish()`, but uses `timeout` for this call only. Pass
  /// `std::nullopt` to disable the timeout for this call.
  ///
  /// @param[in] timeout Maximum duration to wait for finishing the stream, or
  ///   `std::nullopt` for no timeout.
  /// @returns A `FinishFuture` resolving to the finish status.
  [[nodiscard]] FinishFuture Finish(
      std::optional<chrono::SystemClock::duration> timeout) {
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

  /// @returns The timeout applied to each write started from now on, or
  ///   `std::nullopt` if writes do not time out.
  [[nodiscard]] std::optional<chrono::SystemClock::duration> timeout() const {
    return timeout_;
  }

  /// Sets the timeout applied to each write started from now on.
  ///
  /// @param[in] timeout New per-write timeout duration, or `std::nullopt` for
  ///   no timeout.
  void set_timeout(std::optional<chrono::SystemClock::duration> timeout) {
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
  // and gives that future an optional timeout.
  //
  // A write through a closed or empty `Writer` fails the first time it is
  // polled. It never waits, so its timeout is omitted instead of started.
  // Whether the writer is closed is checked before the write starts, because
  // starting `Finish()` closes the writer.
  template <typename StartWrite>
  auto StartWithTimeout(StartWrite&& start_write,
                        std::optional<chrono::SystemClock::duration> timeout) {
    using RpcFuture = std::invoke_result_t<StartWrite&&>;
    // TODO: b/596046408 - Remove once `TimeFuture` registers lazily on first
    // `Pend()`.
    const bool closed = writer_.is_closed();
    return OptionalTimeoutFuture<RpcFuture>(
        std::in_place,
        std::forward<StartWrite>(start_write),
        time_provider(),
        closed ? std::nullopt : timeout);
  }

  async2::TimeProvider<chrono::SystemClock>& time_provider() const {
    return time_provider_ != nullptr ? *time_provider_
                                     : async2::GetSystemTimeProvider();
  }

  std::optional<chrono::SystemClock::duration> timeout_;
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

/// @submodule{pw_rpc2,client}

/// Client-side handle for an active client-streaming RPC opened through a
/// `TimeoutClient`.
///
/// Like `ClientStreamCall`, `writer()` returns a `TimeoutWriter` configured
/// with `ClientTimeouts::write`, and `ReadResponse()` returns a fresh
/// `OptionalTimeoutFuture` bounded by `ClientTimeouts::client_stream_response`.
/// The response timeout starts when `ReadResponse()` is called so streaming
/// requests do not count toward the response wait. If a `ReadResponse()` future
/// times out, only that wait is given up: the call stays open and
/// `ReadResponse()` can be called again (with the default or an override
/// timeout). To end the call, call `Cancel()`, `writer().Cancel()`, or destroy
/// this handle.
template <typename Request = ConstBuf, typename Response = ConstBuf>
class TimeoutClientStreamCall {
 public:
  /// `TimeoutWriter` type used to send client-streaming requests.
  using Writer = TimeoutWriter<Request>;
  /// `OptionalTimeoutFuture` type used to await the final response.
  using ResponseFuture = OptionalTimeoutFuture<rpc2::ReadFuture<Response>>;

  /// Constructs an empty `TimeoutClientStreamCall`.
  constexpr TimeoutClientStreamCall() = default;

  /// Wraps `call` with optional write and response timeouts measured by
  /// `time_provider`.
  ///
  /// @pre `time_provider` must outlive this call and any `Writer` or
  ///   `ResponseFuture` obtained from it.
  /// @param[in] call The underlying client-streaming call to wrap.
  /// @param[in] time_provider Clock source used to measure timeouts. Stored by
  ///   non-owning pointer.
  /// @param[in] write_timeout Optional per-write and `Finish()` timeout.
  /// @param[in] response_timeout Optional default timeout for `ReadResponse()`.
  TimeoutClientStreamCall(
      ClientStreamCall<Request, Response>&& call,
      async2::TimeProvider<chrono::SystemClock>& time_provider,
      std::optional<chrono::SystemClock::duration> write_timeout,
      std::optional<chrono::SystemClock::duration> response_timeout)
      : writer_(std::move(call.writer()), time_provider, write_timeout),
        reader_(internal::CallAccess::TakeReader(std::move(call)),
                time_provider,
                response_timeout) {}

  /// @returns Reference to the timeout-configured request `Writer`.
  [[nodiscard]] Writer& writer() & { return writer_; }
  /// @returns Const reference to the timeout-configured request `Writer`.
  [[nodiscard]] const Writer& writer() const& { return writer_; }
  /// @returns Rvalue reference to the timeout-configured request `Writer`.
  [[nodiscard]] Writer&& writer() && { return std::move(writer_); }
  /// @returns Const rvalue reference to the timeout-configured request
  ///   `Writer`.
  [[nodiscard]] const Writer&& writer() const&& { return std::move(writer_); }

  /// Like `ClientStreamCall::ReadResponse()`, but the returned future resolves
  /// to `kDeadlineExceeded` if the response does not arrive within
  /// `response_timeout()`. Only one `ResponseFuture` may be pending at a time.
  ///
  /// @returns A fresh `ResponseFuture`.
  [[nodiscard]] ResponseFuture ReadResponse() { return reader_.Read(); }

  /// Like `ReadResponse()`, but uses `timeout` for this wait only without
  /// changing `response_timeout()`. Pass `std::nullopt` to wait without a
  /// timeout.
  ///
  /// @param[in] timeout Maximum duration to wait for the response, or
  ///   `std::nullopt` for no timeout.
  /// @returns A fresh `ResponseFuture`.
  [[nodiscard]] ResponseFuture ReadResponse(
      std::optional<chrono::SystemClock::duration> timeout) {
    return reader_.Read(timeout);
  }

  /// Cancels the call. See `Reader::Cancel()`.
  void Cancel() { reader_.Cancel(); }

  /// @returns The configured response timeout, or `std::nullopt` if unset.
  [[nodiscard]] std::optional<chrono::SystemClock::duration> response_timeout()
      const {
    return reader_.timeout();
  }

  /// Updates the response timeout used for future calls to `ReadResponse()`.
  ///
  /// @param[in] timeout New response timeout, or `std::nullopt` for no timeout.
  void set_response_timeout(
      std::optional<chrono::SystemClock::duration> timeout) {
    reader_.set_timeout(timeout);
  }

 private:
  Writer writer_;
  TimeoutReader<Response> reader_;
};

/// `TimeoutClientStreamCall` for raw byte-buffer client-streaming calls.
using RawTimeoutClientStreamCall = TimeoutClientStreamCall<>;

/// Client-side handle for an active bidirectional-streaming RPC opened through
/// a `TimeoutClient`.
///
/// Like `BidiStreamCall`, `writer()` returns a `TimeoutWriter` configured with
/// `ClientTimeouts::write`, and `reader()` returns a `TimeoutReader`
/// configured with `ClientTimeouts::read`.
template <typename Request = ConstBuf, typename Response = ConstBuf>
class TimeoutBidiStreamCall {
 public:
  /// `TimeoutWriter` type used to send requests.
  using Writer = TimeoutWriter<Request>;
  /// `TimeoutReader` type used to read responses.
  using Reader = TimeoutReader<Response>;

  /// Constructs an empty `TimeoutBidiStreamCall`.
  constexpr TimeoutBidiStreamCall() = default;

  /// Wraps `call` with optional write and read timeouts measured by
  /// `time_provider`.
  ///
  /// @pre `time_provider` must outlive this call and any `Writer` or `Reader`
  ///   obtained from it.
  /// @param[in] call The underlying bidirectional-streaming call to wrap.
  /// @param[in] time_provider Clock source used to measure timeouts. Stored by
  ///   non-owning pointer.
  /// @param[in] write_timeout Optional per-write and `Finish()` timeout.
  /// @param[in] read_timeout Optional per-read timeout.
  TimeoutBidiStreamCall(
      BidiStreamCall<Request, Response>&& call,
      async2::TimeProvider<chrono::SystemClock>& time_provider,
      std::optional<chrono::SystemClock::duration> write_timeout,
      std::optional<chrono::SystemClock::duration> read_timeout)
      : writer_(std::move(call.writer()), time_provider, write_timeout),
        reader_(std::move(call.reader()), time_provider, read_timeout) {}

  /// @returns Reference to the timeout-configured request `Writer`.
  [[nodiscard]] Writer& writer() & { return writer_; }
  /// @returns Const reference to the timeout-configured request `Writer`.
  [[nodiscard]] const Writer& writer() const& { return writer_; }
  /// @returns Rvalue reference to the timeout-configured request `Writer`.
  [[nodiscard]] Writer&& writer() && { return std::move(writer_); }
  /// @returns Const rvalue reference to the timeout-configured request
  ///   `Writer`.
  [[nodiscard]] const Writer&& writer() const&& { return std::move(writer_); }

  /// @returns Reference to the timeout-configured response `Reader`.
  [[nodiscard]] Reader& reader() & { return reader_; }
  /// @returns Const reference to the timeout-configured response `Reader`.
  [[nodiscard]] const Reader& reader() const& { return reader_; }
  /// @returns Rvalue reference to the timeout-configured response `Reader`.
  [[nodiscard]] Reader&& reader() && { return std::move(reader_); }
  /// @returns Const rvalue reference to the timeout-configured response
  ///   `Reader`.
  [[nodiscard]] const Reader&& reader() const&& { return std::move(reader_); }

 private:
  Writer writer_;
  Reader reader_;
};

/// `TimeoutBidiStreamCall` for raw byte-buffer bidirectional-streaming calls.
using RawTimeoutBidiStreamCall = TimeoutBidiStreamCall<>;

/// @endsubmodule

namespace internal {

template <typename Response>
struct WrapServerStreamTransform {
  async2::TimeProvider<chrono::SystemClock>* time_provider = nullptr;
  std::optional<chrono::SystemClock::duration> read_timeout;

  RpcResult<TimeoutReader<Response>> operator()(
      RpcResult<Reader<Response>>&& result) const {
    if (!result.ok()) {
      return result.status();
    }
    return TimeoutReader<Response>(
        std::move(*result), *time_provider, read_timeout);
  }
};

template <typename Request, typename Response>
struct WrapClientStreamTransform {
  async2::TimeProvider<chrono::SystemClock>* time_provider = nullptr;
  std::optional<chrono::SystemClock::duration> write_timeout;
  std::optional<chrono::SystemClock::duration> response_timeout;

  RpcResult<TimeoutClientStreamCall<Request, Response>> operator()(
      RpcResult<ClientStreamCall<Request, Response>>&& result) const {
    if (!result.ok()) {
      return result.status();
    }
    return TimeoutClientStreamCall<Request, Response>(
        std::move(*result), *time_provider, write_timeout, response_timeout);
  }
};

template <typename Request, typename Response>
struct WrapBidiStreamTransform {
  async2::TimeProvider<chrono::SystemClock>* time_provider = nullptr;
  std::optional<chrono::SystemClock::duration> write_timeout;
  std::optional<chrono::SystemClock::duration> read_timeout;

  RpcResult<TimeoutBidiStreamCall<Request, Response>> operator()(
      RpcResult<BidiStreamCall<Request, Response>>&& result) const {
    if (!result.ok()) {
      return result.status();
    }
    return TimeoutBidiStreamCall<Request, Response>(
        std::move(*result), *time_provider, write_timeout, read_timeout);
  }
};

}  // namespace internal

/// @submodule{pw_rpc2,client}

/// Future returned by `TimeoutClient` server-streaming methods; resolves to
/// `RpcResult<TimeoutReader<Response>>`.
template <typename Request = ConstBuf, typename Response = ConstBuf>
using TimeoutServerStreamFuture = internal::TransformedTimeoutFuture<
    ServerStreamFuture<Request, Response>,
    internal::WrapServerStreamTransform<Response>>;

/// Future returned by `TimeoutClient` client-streaming methods; resolves to
/// `RpcResult<TimeoutClientStreamCall<Request, Response>>`.
template <typename Request = ConstBuf, typename Response = ConstBuf>
using TimeoutClientStreamFuture = internal::TransformedTimeoutFuture<
    ClientStreamFuture<Request, Response>,
    internal::WrapClientStreamTransform<Request, Response>>;
/// `TimeoutClientStreamFuture` for raw byte-buffer client-streaming calls.
using RawTimeoutClientStreamFuture = TimeoutClientStreamFuture<>;

/// Future returned by `TimeoutClient` bidirectional-streaming methods; resolves
/// to `RpcResult<TimeoutBidiStreamCall<Request, Response>>`.
template <typename Request = ConstBuf, typename Response = ConstBuf>
using TimeoutBidiStreamFuture = internal::TransformedTimeoutFuture<
    BidiStreamFuture<Request, Response>,
    internal::WrapBidiStreamTransform<Request, Response>>;
/// `TimeoutBidiStreamFuture` for raw byte-buffer bidirectional-streaming calls.
using RawTimeoutBidiStreamFuture = TimeoutBidiStreamFuture<>;

static_assert(async2::Future<OptionalTimeoutFuture<UnaryFuture<>>>);
static_assert(async2::Future<TimeoutServerStreamFuture<>>);
static_assert(async2::Future<RawTimeoutClientStreamFuture>);
static_assert(async2::Future<RawTimeoutBidiStreamFuture>);

/// Per-operation default timeouts for a generated `TimeoutClient`.
///
/// Unset fields (`std::nullopt`) leave those operations without a timeout.
struct ClientTimeouts {
  /// Default timeout for unary calls (and, with in-place reservation, buffer
  /// reservation only).
  std::optional<chrono::SystemClock::duration> unary;
  /// Default per-read timeout on `TimeoutReader`s returned by server- and
  /// bidirectional-streaming calls.
  std::optional<chrono::SystemClock::duration> read;
  /// Default timeout for starting streaming calls and for each write and
  /// `Finish()` on `TimeoutWriter`s returned by client- and
  /// bidirectional-streaming calls.
  std::optional<chrono::SystemClock::duration> write;
  /// Default timeout for awaiting `ReadResponse()` on
  /// `TimeoutClientStreamCall`s.
  std::optional<chrono::SystemClock::duration> client_stream_response;
};

/// Wraps a generated service client with per-operation default timeouts in
/// `timeouts`, measured by `time_provider`.
///
/// Omitted fields in `timeouts` leave those operations without a timeout.
/// Per-call timeout arguments override the default start/unary timeout while
/// preserving the client's `timeouts` for returned streams. `TimeoutClient`
/// always uses `pw::chrono::SystemClock`; passing a `TimeProvider` for another
/// clock is rejected directly rather than matching the generic future overload.
///
/// @pre `time_provider` is stored by non-owning pointer and must outlive the
///   returned `TimeoutClient` and any futures or stream handles it produces.
/// @param[in] client Generated service client to wrap.
/// @param[in] time_provider Clock source used to measure timeouts.
/// @param[in] timeouts Per-operation default timeouts to apply.
/// @returns The service's generated `TimeoutClient`.
template <typename GeneratedClient,
          typename = std::enable_if_t<
              std::is_base_of_v<internal::GeneratedServiceClient,
                                std::decay_t<GeneratedClient>>>>
[[nodiscard]] auto WithTimeout(
    const GeneratedClient& client,
    async2::TimeProvider<chrono::SystemClock>& time_provider,
    const ClientTimeouts& timeouts) {
  return typename GeneratedClient::PwInternal_TimeoutClient(
      client, timeouts, time_provider);
}

/// Like `WithTimeout(client, time_provider, timeouts)`, but measures `timeouts`
/// with the system clock.
///
/// @param[in] client Generated service client to wrap.
/// @param[in] timeouts Per-operation default timeouts to apply.
/// @returns The service's generated `TimeoutClient`.
template <typename GeneratedClient,
          typename = std::enable_if_t<
              std::is_base_of_v<internal::GeneratedServiceClient,
                                std::decay_t<GeneratedClient>>>>
[[nodiscard]] auto WithTimeout(const GeneratedClient& client,
                               const ClientTimeouts& timeouts) {
  return WithTimeout(client, async2::GetSystemTimeProvider(), timeouts);
}

/// @endsubmodule

}  // namespace pw::rpc2
