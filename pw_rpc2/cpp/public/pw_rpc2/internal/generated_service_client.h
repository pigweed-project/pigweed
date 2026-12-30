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

#include "pw_assert/assert.h"
#include "pw_async2/system_time_provider.h"
#include "pw_async2/time_provider.h"
#include "pw_buf/buf.h"
#include "pw_chrono/system_clock.h"
#include "pw_rpc2/client.h"
#include "pw_rpc2/internal/serialize.h"
#include "pw_rpc2/method_type.h"
#include "pw_rpc2/service_client.h"
#include "pw_rpc2/timeout.h"
#include "pw_rpc2/write_reservation.h"

namespace pw::rpc2::internal {

/// Restricts `client.Method(max_message_size)` to integers other than `bool`.
///
/// Being a template also prevents braced initializers (`client.Method({})`)
/// from matching, so they select the message overload instead.
template <typename Size>
using EnableIfMessageSize =
    std::enable_if_t<std::is_integral_v<Size> && !std::is_same_v<Size, bool>>;

/// Converts the argument of `client.Method(max_message_size)` to `size_t`.
/// Negative sizes are a programming error, so they are caught in debug builds
/// rather than wrapping around to a huge reservation.
template <typename Size>
size_t MessageSize(Size max_message_size) {
  static_assert(sizeof(Size) <= sizeof(size_t),
                "max_message_size cannot be larger than size_t");
  if constexpr (std::is_signed_v<Size>) {
    PW_DASSERT(max_message_size >= 0);
  }
  return static_cast<size_t>(max_message_size);
}

/// Base class for generated per-service clients. Provides the call-initiation
/// helpers that generated code wraps in typed, per-method functions.
class GeneratedServiceClient : public ServiceClient {
 protected:
  /// Constructs a service client with no connection. Calls on it fail with
  /// `kClosed`.
  constexpr GeneratedServiceClient() = default;

  /// Binds `client` to the service with ID `service_id`.
  GeneratedServiceClient(const Client& client, uint32_t service_id)
      : ServiceClient(client, service_id) {}

  // To limit code size, these templates do only message-type-dependent work.
  // Everything else is in `StartCall()`. Calls are allocated immediately, but
  // nothing is sent until the returned future is polled.

  /// Starts a unary call that sends `request`.
  template <typename Request, typename Response, typename R>
  [[nodiscard]] UnaryFuture<Request, Response> CallUnary(uint32_t method_id,
                                                         R&& request) const {
    static_assert(
        std::is_same_v<std::remove_cv_t<std::remove_reference_t<R>>, Request>);
    static_assert(std::is_rvalue_reference_v<R&&> ||
                  kIsCopyableMessage<Request>);
    ReserveWriteFuture req;
    if constexpr (std::is_same_v<Request, ConstBuf>) {
      req = StartReservedCall(method_id, MethodType::kUnary, request.size());
    } else {
      req = StartCall(
          method_id, MethodType::kUnary, &request, &RequestSize<Request>, 0);
    }
    return UnaryFuture<Request, Response>(std::move(req),
                                          std::forward<R>(request));
  }

  /// Starts a unary call that reserves up to `max_message_size` bytes for the
  /// request.
  template <typename Response>
  [[nodiscard]] UnaryReserveFuture<Response> ReserveUnary(
      uint32_t method_id, size_t max_message_size) const {
    return UnaryReserveFuture<Response>(
        StartReservedCall(method_id, MethodType::kUnary, max_message_size));
  }

  /// Starts a server-streaming call that sends `request`.
  template <typename Request, typename Response, typename R>
  [[nodiscard]] ServerStreamFuture<Request, Response> CallServerStream(
      uint32_t method_id, R&& request) const {
    static_assert(
        std::is_same_v<std::remove_cv_t<std::remove_reference_t<R>>, Request>);
    static_assert(std::is_rvalue_reference_v<R&&> ||
                  kIsCopyableMessage<Request>);
    ReserveWriteFuture req;
    if constexpr (std::is_same_v<Request, ConstBuf>) {
      req = StartReservedCall(
          method_id, MethodType::kServerStreaming, request.size());
    } else {
      req = StartCall(method_id,
                      MethodType::kServerStreaming,
                      &request,
                      &RequestSize<Request>,
                      0);
    }
    return ServerStreamFuture<Request, Response>(std::move(req),
                                                 std::forward<R>(request));
  }

  /// Starts a server-streaming call that reserves up to `max_message_size`
  /// bytes for the request.
  template <typename Response>
  [[nodiscard]] ServerStreamReserveFuture<Response> ReserveServerStream(
      uint32_t method_id, size_t max_message_size) const {
    return ServerStreamReserveFuture<Response>(StartReservedCall(
        method_id, MethodType::kServerStreaming, max_message_size));
  }

  /// Starts a client-streaming call.
  template <typename Request, typename Response>
  [[nodiscard]] ClientStreamFuture<Request, Response> CallClientStream(
      uint32_t method_id) const {
    return ClientStreamFuture<Request, Response>(
        StartReservedCall(method_id, MethodType::kClientStreaming, 0));
  }

  /// Starts a bidirectional-streaming call.
  template <typename Request, typename Response>
  [[nodiscard]] BidiStreamFuture<Request, Response> CallBidiStream(
      uint32_t method_id) const {
    return BidiStreamFuture<Request, Response>(
        StartReservedCall(method_id, MethodType::kBidirectionalStreaming, 0));
  }

 private:
  template <typename, uint32_t, MethodType, typename>
  friend class CopyMethod;
  template <typename, typename, uint32_t, MethodType, typename>
  friend class TimeoutCopyMethod;

  /// Returns the number of bytes to reserve for `request`, given the largest
  /// message a start packet can carry.
  using RequestSizeFn = size_t (*)(const void* request, size_t payload_limit);

  template <typename Request>
  static size_t RequestSize(const void* request, size_t payload_limit) {
    return ReservationSize(*static_cast<const Request*>(request),
                           payload_limit);
  }

  /// Allocates a call and reserves its start packet. If `size_request` is
  /// provided, it computes the number of payload bytes to reserve; otherwise
  /// `max_message_size` bytes are reserved.
  ///
  /// Failures are reported through the returned reservation future:
  ///
  /// * `kClosed`: the client is empty or was closed.
  /// * `kResourceExhausted`: the call could not be allocated.
  /// * `kMessageTooLarge`: the request exceeds the transport's maximum write
  ///   size.
  /// * The reason the connection closed (`kDisconnected` or `kProtocolError`),
  ///   if it closed on its own, including when the client ran out of call IDs
  ///   while creating this call.
  ReserveWriteFuture StartCall(uint32_t method_id,
                               MethodType type,
                               const void* request,
                               RequestSizeFn size_request,
                               size_t max_message_size) const;

  /// Like `StartCall()`, but reserves `max_message_size` bytes directly.
  ReserveWriteFuture StartReservedCall(uint32_t method_id,
                                       MethodType type,
                                       size_t max_message_size) const {
    return StartCall(method_id, type, nullptr, nullptr, max_message_size);
  }
};

/// Provides `client.Method::Copy(request)` for a unary or server-streaming
/// method.
///
/// Generated clients inherit one of these per single-request method through a
/// base class that aliases it to the method name (`using Method = ...;`).
/// `client.Method` resolves to the member function, while `client.Method::Copy`
/// resolves to the type alias because lookup before `::` considers only types
/// and namespaces.
template <typename DerivedClient,
          uint32_t kMethodId,
          MethodType kType,
          typename Response>
class CopyMethod {
 public:
  using Future = std::conditional_t<kType == MethodType::kUnary,
                                    UnaryFuture<ConstBuf, Response>,
                                    ServerStreamFuture<ConstBuf, Response>>;

  /// Starts a call that copies `request` into the outbound buffer.
  ///
  /// Pass `ConstBuf::Unowned(bytes)` to copy from bytes that outlive the
  /// returned future, or move in an owned `ConstBuf`, which is released once
  /// copied.
  [[nodiscard]] Future Copy(ConstBuf&& request) const {
    const GeneratedServiceClient& client =
        static_cast<const DerivedClient&>(*this);
    if constexpr (kType == MethodType::kUnary) {
      return client.CallUnary<ConstBuf, Response>(kMethodId,
                                                  std::move(request));
    } else {
      return client.CallServerStream<ConstBuf, Response>(kMethodId,
                                                         std::move(request));
    }
  }

  /// Like `Copy(request)`, but gives up after `timeout`, as measured by
  /// `time_provider`, and resolves to `kDeadlineExceeded`.
  ///
  /// For a unary method, the timeout covers the whole call, which is
  /// cancelled. For a server-streaming method, it covers only starting the
  /// call: sending the request.
  [[nodiscard]] auto Copy(
      ConstBuf&& request,
      chrono::SystemClock::duration timeout,
      async2::TimeProvider<chrono::SystemClock>& time_provider =
          async2::GetSystemTimeProvider()) const {
    return WithTimeout(Copy(std::move(request)), time_provider, timeout);
  }

 protected:
  constexpr CopyMethod() = default;
  constexpr CopyMethod(const CopyMethod&) = default;
  constexpr CopyMethod& operator=(const CopyMethod&) = default;
};

template <typename DerivedClient, uint32_t kMethodId, typename Response>
using UnaryCopyMethod =
    CopyMethod<DerivedClient, kMethodId, MethodType::kUnary, Response>;

template <typename DerivedClient, uint32_t kMethodId, typename Response>
using ServerStreamCopyMethod = CopyMethod<DerivedClient,
                                          kMethodId,
                                          MethodType::kServerStreaming,
                                          Response>;

/// Base class for generated per-service clients with per-operation default
/// timeouts.
///
/// Wraps a service's `Client` together with a `ClientTimeouts` configuration
/// and `TimeProvider`. Operations without an explicit timeout use the
/// corresponding field in `timeouts()` (or no timeout if unset) and
/// `time_provider()`.
template <typename ServiceClientT>
class GeneratedTimeoutClient {
 public:
  const Client& client() const {
    return static_cast<const ServiceClient&>(service_client_).client();
  }

  [[nodiscard]] bool is_open() const {
    return static_cast<const ServiceClient&>(service_client_).is_open();
  }

  /// The wrapped generated `Client`. Calls on it directly have no default
  /// timeouts.
  const ServiceClientT& service_client() const { return service_client_; }

  /// The per-operation default timeouts applied when no override is passed.
  [[nodiscard]] const ClientTimeouts& timeouts() const { return timeouts_; }
  void set_timeouts(const ClientTimeouts& timeouts) { timeouts_ = timeouts; }

  /// The time provider used for the default timeouts, returned streams, and
  /// per-call timeout overrides that do not pass a time provider.
  [[nodiscard]] async2::TimeProvider<chrono::SystemClock>& time_provider()
      const {
    return time_provider_ != nullptr ? *time_provider_
                                     : async2::GetSystemTimeProvider();
  }

 protected:
  constexpr GeneratedTimeoutClient() = default;

  GeneratedTimeoutClient(
      ServiceClientT service_client,
      const ClientTimeouts& timeouts,
      async2::TimeProvider<chrono::SystemClock>& time_provider)
      : timeouts_(timeouts),
        service_client_(std::move(service_client)),
        time_provider_(&time_provider) {}

  GeneratedTimeoutClient(const GeneratedTimeoutClient&) = default;
  GeneratedTimeoutClient& operator=(const GeneratedTimeoutClient&) = default;
  GeneratedTimeoutClient(GeneratedTimeoutClient&&) noexcept = default;
  GeneratedTimeoutClient& operator=(GeneratedTimeoutClient&&) noexcept =
      default;

  template <typename FutureT>
  [[nodiscard]] auto WrapUnary(FutureT&& future) const {
    return internal::WithOptionalTimeout(
        std::forward<FutureT>(future), time_provider(), timeouts_.unary);
  }

  template <typename FutureT>
  [[nodiscard]] auto WrapUnary(FutureT&& future,
                               chrono::SystemClock::duration timeout) const {
    return WrapUnary(std::forward<FutureT>(future), timeout, time_provider());
  }

  template <typename FutureT>
  [[nodiscard]] auto WrapUnary(
      FutureT&& future,
      chrono::SystemClock::duration timeout,
      async2::TimeProvider<chrono::SystemClock>& tp) const {
    return internal::WithOptionalTimeout(
        std::forward<FutureT>(future), tp, timeout);
  }

  template <MethodType kType, typename FutureT>
  [[nodiscard]] auto WrapReserve(FutureT&& future) const {
    constexpr std::optional<chrono::SystemClock::duration> ClientTimeouts::*
        kField = kType == MethodType::kUnary ? &ClientTimeouts::unary
                                             : &ClientTimeouts::write;
    return internal::WithOptionalTimeout(
        std::forward<FutureT>(future), time_provider(), timeouts_.*kField);
  }

  template <typename Req, typename Resp>
  [[nodiscard]] TimeoutServerStreamFuture<Req, Resp> WrapServerStream(
      ServerStreamFuture<Req, Resp>&& future,
      std::optional<chrono::SystemClock::duration> start_timeout,
      async2::TimeProvider<chrono::SystemClock>& start_tp) const {
    return TimeoutServerStreamFuture<Req, Resp>(
        std::in_place,
        std::move(future),
        start_tp,
        start_timeout,
        WrapServerStreamTransform<Resp>{&time_provider(), timeouts_.read});
  }

  template <typename Req, typename Resp>
  [[nodiscard]] TimeoutServerStreamFuture<Req, Resp> WrapServerStream(
      ServerStreamFuture<Req, Resp>&& future) const {
    return WrapServerStream(
        std::move(future), timeouts_.write, time_provider());
  }

  template <typename Req, typename Resp>
  [[nodiscard]] TimeoutServerStreamFuture<Req, Resp> WrapServerStream(
      ServerStreamFuture<Req, Resp>&& future,
      chrono::SystemClock::duration timeout) const {
    return WrapServerStream(std::move(future), timeout, time_provider());
  }

  template <typename Req, typename Resp>
  [[nodiscard]] TimeoutClientStreamFuture<Req, Resp> WrapClientStream(
      ClientStreamFuture<Req, Resp>&& future,
      std::optional<chrono::SystemClock::duration> start_timeout,
      async2::TimeProvider<chrono::SystemClock>& start_tp) const {
    return TimeoutClientStreamFuture<Req, Resp>(
        std::in_place,
        std::move(future),
        start_tp,
        start_timeout,
        WrapClientStreamTransform<Req, Resp>{&time_provider(),
                                             timeouts_.write,
                                             timeouts_.client_stream_response});
  }

  template <typename Req, typename Resp>
  [[nodiscard]] TimeoutClientStreamFuture<Req, Resp> WrapClientStream(
      ClientStreamFuture<Req, Resp>&& future) const {
    return WrapClientStream(
        std::move(future), timeouts_.write, time_provider());
  }

  template <typename Req, typename Resp>
  [[nodiscard]] TimeoutClientStreamFuture<Req, Resp> WrapClientStream(
      ClientStreamFuture<Req, Resp>&& future,
      chrono::SystemClock::duration timeout) const {
    return WrapClientStream(std::move(future), timeout, time_provider());
  }

  template <typename Req, typename Resp>
  [[nodiscard]] TimeoutBidiStreamFuture<Req, Resp> WrapBidiStream(
      BidiStreamFuture<Req, Resp>&& future,
      std::optional<chrono::SystemClock::duration> start_timeout,
      async2::TimeProvider<chrono::SystemClock>& start_tp) const {
    return TimeoutBidiStreamFuture<Req, Resp>(
        std::in_place,
        std::move(future),
        start_tp,
        start_timeout,
        WrapBidiStreamTransform<Req, Resp>{
            &time_provider(), timeouts_.write, timeouts_.read});
  }

  template <typename Req, typename Resp>
  [[nodiscard]] TimeoutBidiStreamFuture<Req, Resp> WrapBidiStream(
      BidiStreamFuture<Req, Resp>&& future) const {
    return WrapBidiStream(std::move(future), timeouts_.write, time_provider());
  }

  template <typename Req, typename Resp>
  [[nodiscard]] TimeoutBidiStreamFuture<Req, Resp> WrapBidiStream(
      BidiStreamFuture<Req, Resp>&& future,
      chrono::SystemClock::duration timeout) const {
    return WrapBidiStream(std::move(future), timeout, time_provider());
  }

 private:
  template <typename, typename, uint32_t, MethodType, typename>
  friend class TimeoutCopyMethod;

  ClientTimeouts timeouts_;
  ServiceClientT service_client_;
  async2::TimeProvider<chrono::SystemClock>* time_provider_ = nullptr;
};

/// Provides `timeout_client.Method::Copy(request)` for a unary or
/// server-streaming method on a generated `TimeoutClient`.
template <typename DerivedTimeoutClient,
          typename ServiceClientT,
          uint32_t kMethodId,
          MethodType kType,
          typename Response>
class TimeoutCopyMethod {
 public:
  /// Starts a call that copies `request` into the outbound buffer, using the
  /// client's default timeouts.
  [[nodiscard]] auto Copy(ConstBuf&& request) const {
    const GeneratedServiceClient& service_client = Base().service_client();
    if constexpr (kType == MethodType::kUnary) {
      return Base().WrapUnary(service_client.CallUnary<ConstBuf, Response>(
          kMethodId, std::move(request)));
    } else {
      return Base().WrapServerStream(
          service_client.CallServerStream<ConstBuf, Response>(
              kMethodId, std::move(request)));
    }
  }

  /// Like `Copy(request)`, overriding the default unary or start timeout while
  /// keeping the client's time provider and stream timeouts.
  [[nodiscard]] auto Copy(ConstBuf&& request,
                          chrono::SystemClock::duration timeout) const {
    return Copy(std::move(request), timeout, Base().time_provider());
  }

  /// Like `Copy(request)`, overriding both the timeout and time provider for
  /// unary completion or starting a server stream.
  [[nodiscard]] auto Copy(
      ConstBuf&& request,
      chrono::SystemClock::duration timeout,
      async2::TimeProvider<chrono::SystemClock>& time_provider) const {
    const GeneratedServiceClient& service_client = Base().service_client();
    if constexpr (kType == MethodType::kUnary) {
      return Base().WrapUnary(service_client.CallUnary<ConstBuf, Response>(
                                  kMethodId, std::move(request)),
                              timeout,
                              time_provider);
    } else {
      return Base().WrapServerStream(
          service_client.CallServerStream<ConstBuf, Response>(
              kMethodId, std::move(request)),
          timeout,
          time_provider);
    }
  }

 protected:
  constexpr TimeoutCopyMethod() = default;
  constexpr TimeoutCopyMethod(const TimeoutCopyMethod&) = default;
  constexpr TimeoutCopyMethod& operator=(const TimeoutCopyMethod&) = default;
  constexpr TimeoutCopyMethod(TimeoutCopyMethod&&) noexcept = default;
  constexpr TimeoutCopyMethod& operator=(TimeoutCopyMethod&&) noexcept =
      default;

 private:
  const GeneratedTimeoutClient<ServiceClientT>& Base() const {
    return static_cast<const DerivedTimeoutClient&>(*this);
  }
};

template <typename DerivedTimeoutClient,
          typename ServiceClientT,
          uint32_t kMethodId,
          typename Response>
using UnaryTimeoutCopyMethod = TimeoutCopyMethod<DerivedTimeoutClient,
                                                 ServiceClientT,
                                                 kMethodId,
                                                 MethodType::kUnary,
                                                 Response>;

template <typename DerivedTimeoutClient,
          typename ServiceClientT,
          uint32_t kMethodId,
          typename Response>
using ServerStreamTimeoutCopyMethod =
    TimeoutCopyMethod<DerivedTimeoutClient,
                      ServiceClientT,
                      kMethodId,
                      MethodType::kServerStreaming,
                      Response>;

}  // namespace pw::rpc2::internal
