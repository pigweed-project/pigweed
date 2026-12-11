// Copyright 2024 The Pigweed Authors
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

#include "pw_async2/time_provider.h"

#include "pw_assert/check.h"
#include "pw_async2/context.h"
#include "pw_async2/waker.h"

namespace pw::async2::internal {

void AssertTimeFutureObjectsAllGone(bool is_empty) { PW_CHECK(is_empty); }

void StoreTimeFutureWaker(Context& cx, Waker& waker) {
  PW_ASYNC_STORE_WAKER(cx, waker, "TimeFuture is waiting for a time_point");
}

}  // namespace pw::async2::internal
