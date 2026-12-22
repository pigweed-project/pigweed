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

#include <cstdint>
#include <utility>

#include "pw_async2/basic_dispatcher.h"
#include "pw_async2/context.h"
#include "pw_async2/func_task.h"
#include "pw_async2/oneshot.h"
#include "pw_async2/poll.h"
#include "pw_async2/size_report/async2_baseline.h"
#include "pw_async2/size_report/size_report.h"
#include "pw_bloat/bloat_this_binary.h"

namespace pw::async2::size_report {

struct MoveOnly {
  explicit MoveOnly(uint32_t v) : val(static_cast<int>(v)) {}
  MoveOnly(MoveOnly&& other) noexcept : val(std::exchange(other.val, -1)) {}
  MoveOnly& operator=(MoveOnly&& other) noexcept {
    val = std::exchange(other.val, -1);
    return *this;
  }
  MoveOnly(const MoveOnly&) = delete;
  MoveOnly& operator=(const MoveOnly&) = delete;
  ~MoveOnly() {
    volatile int sink = val;
    static_cast<void>(sink);
  }

  explicit operator int() const { return val; }

  int val;
};

namespace {

template <typename T, typename Sender, typename Receiver>
int RunOneshot(volatile uint32_t& mask, Sender& tx, Receiver& rx) {
  BasicDispatcher& dispatcher = GetDispatcher();
  auto fut = rx.Receive();
  int value = -1;
  bool ready = false;
  FuncTask task([&](Context& cx) -> Poll<> {
    auto poll = fut.Pend(cx);
    if (poll.IsPending()) {
      return Pending();
    }
    ready = true;
    if (poll->has_value()) {
      value = static_cast<int>(**poll);
    }
    return Ready();
  });
  dispatcher.Post(task);

  dispatcher.RunUntilStalled();
  PW_BLOAT_COND(!ready, mask);

  tx.Send(static_cast<T>(mask));

  dispatcher.RunUntilStalled();
  PW_BLOAT_COND(ready, mask);

  return value;
}

template <typename T>
int MeasureInline(volatile uint32_t& mask) {
  auto pair = CreateInlineOneshot<T>();
  return RunOneshot<T>(mask, pair.first, pair.second);
}

}  // namespace

int Measure() {
  volatile uint32_t mask = bloat::kDefaultMask;
  int result = SetAsync2Baseline(mask);

#ifdef _PW_ASYNC2_SIZE_REPORT_ONESHOT_INLINE_INT
  result += MeasureInline<int>(mask);
#endif  // _PW_ASYNC2_SIZE_REPORT_ONESHOT_INLINE_INT
#ifdef _PW_ASYNC2_SIZE_REPORT_ONESHOT_INLINE_UNSIGNED
  result += MeasureInline<unsigned>(mask);
#endif  // _PW_ASYNC2_SIZE_REPORT_ONESHOT_INLINE_UNSIGNED
#ifdef _PW_ASYNC2_SIZE_REPORT_ONESHOT_INLINE_MOVE_ONLY
  result += MeasureInline<MoveOnly>(mask);
#endif  // _PW_ASYNC2_SIZE_REPORT_ONESHOT_INLINE_MOVE_ONLY

  return result;
}

}  // namespace pw::async2::size_report

int main() { return pw::async2::size_report::Measure(); }
