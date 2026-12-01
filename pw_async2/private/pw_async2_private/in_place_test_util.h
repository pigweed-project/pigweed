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

#include <type_traits>
#include <utility>

#include "pw_assert/assert.h"
#include "pw_async2/context.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_async2/waker.h"

namespace pw::async2::test {

struct MoveCounters {
  int constructed = 0;
  int moved = 0;
  int destroyed = 0;
};

template <typename ValueType>
class MoveCountingFuture {
 public:
  using value_type = ValueType;

  constexpr MoveCountingFuture() = default;

  MoveCountingFuture(MoveCounters& counters,
                     int value = 0,
                     bool ready_immediately = true)
      : counters_(&counters),
        value_(value),
        ready_(ready_immediately),
        state_(FutureState::kPending) {
    ++counters_->constructed;
  }

  MoveCountingFuture(const MoveCountingFuture&) = delete;
  MoveCountingFuture& operator=(const MoveCountingFuture&) = delete;

  MoveCountingFuture(MoveCountingFuture&& other) noexcept
      : counters_(other.counters_),
        value_(other.value_),
        ready_(other.ready_),
        state_(std::move(other.state_)),
        waker_(std::move(other.waker_)) {
    if (counters_ != nullptr) {
      ++counters_->moved;
    }
    other.counters_ = nullptr;
    other.ready_ = false;
  }

  MoveCountingFuture& operator=(MoveCountingFuture&& other) noexcept {
    if (this != &other) {
      Destroy();
      counters_ = other.counters_;
      value_ = other.value_;
      ready_ = other.ready_;
      state_ = std::move(other.state_);
      waker_ = std::move(other.waker_);
      if (counters_ != nullptr) {
        ++counters_->moved;
      }
      other.counters_ = nullptr;
      other.ready_ = false;
    }
    return *this;
  }

  ~MoveCountingFuture() { Destroy(); }

  [[nodiscard]] constexpr bool is_pendable() const {
    return state_.is_pendable();
  }
  [[nodiscard]] constexpr bool is_complete() const {
    return state_.is_complete();
  }

  Poll<ValueType> Pend(Context& cx) {
    PW_ASSERT(is_pendable());
    if (!ready_) {
      PW_ASYNC_STORE_WAKER(cx, waker_, "MoveCountingFuture");
      return Pending();
    }
    state_.MarkComplete();
    if constexpr (std::is_void_v<ValueType>) {
      return Ready();
    } else {
      return Ready(value_);
    }
  }

  void MakeReady() {
    ready_ = true;
    waker_.Wake();
  }

 private:
  void Destroy() {
    if (counters_ != nullptr) {
      ++counters_->destroyed;
      counters_ = nullptr;
    }
  }

  MoveCounters* counters_ = nullptr;
  int value_ = 0;
  bool ready_ = false;
  FutureState state_;
  Waker waker_;
};

static_assert(Future<MoveCountingFuture<int>>);
static_assert(Future<MoveCountingFuture<void>>);

class InnerInPlaceFuture {
 public:
  using value_type = int;

  constexpr InnerInPlaceFuture() = default;

  InnerInPlaceFuture(std::in_place_t, MoveCounters& counters, int value)
      : counters_(&counters), value_(value), state_(FutureState::kPending) {
    ++counters_->constructed;
  }

  InnerInPlaceFuture(const InnerInPlaceFuture&) = delete;
  InnerInPlaceFuture& operator=(const InnerInPlaceFuture&) = delete;

  InnerInPlaceFuture(InnerInPlaceFuture&& other) noexcept
      : counters_(other.counters_),
        value_(other.value_),
        state_(std::move(other.state_)) {
    if (counters_ != nullptr) {
      ++counters_->moved;
    }
    other.counters_ = nullptr;
  }

  InnerInPlaceFuture& operator=(InnerInPlaceFuture&& other) noexcept {
    if (this != &other) {
      Destroy();
      counters_ = other.counters_;
      value_ = other.value_;
      state_ = std::move(other.state_);
      if (counters_ != nullptr) {
        ++counters_->moved;
      }
      other.counters_ = nullptr;
    }
    return *this;
  }

  ~InnerInPlaceFuture() { Destroy(); }

  [[nodiscard]] constexpr bool is_pendable() const {
    return state_.is_pendable();
  }
  [[nodiscard]] constexpr bool is_complete() const {
    return state_.is_complete();
  }

  Poll<int> Pend(Context&) {
    PW_ASSERT(is_pendable());
    state_.MarkComplete();
    return Ready(value_);
  }

 private:
  void Destroy() {
    if (counters_ != nullptr) {
      ++counters_->destroyed;
      counters_ = nullptr;
    }
  }

  MoveCounters* counters_ = nullptr;
  int value_ = 0;
  FutureState state_;
};

static_assert(Future<InnerInPlaceFuture>);

}  // namespace pw::async2::test
