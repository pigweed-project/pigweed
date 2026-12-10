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

#include <type_traits>

namespace pw::containers::internal {

/// Increments `index` by `count`, modulo `capacity`.
///
/// Precondition: Either `index < capacity` and `count <= capacity`, or
/// `capacity == 0 && index == 0 && count == 0`. Container API entry points are
/// responsible for enforcing bounds via `PW_ASSERT`/`PW_DASSERT`.
template <typename T>
constexpr void IncrementWithWrap(T& index, T count, T capacity) {
  static_assert(std::is_unsigned_v<T>, "Type must be unsigned.");
  const T until_end = static_cast<T>(capacity - index);
  if (count < until_end) {
    index = static_cast<T>(index + count);
  } else {
    index = static_cast<T>(count - until_end);
  }
}

/// Decrements `index` by `count`, modulo `capacity`.
///
/// Precondition: Either `index < capacity` and `count <= capacity`, or
/// `capacity == 0 && index == 0 && count == 0`. Container API entry points are
/// responsible for enforcing bounds via `PW_ASSERT`/`PW_DASSERT`.
template <typename T>
constexpr void DecrementWithWrap(T& index, T count, T capacity) {
  static_assert(std::is_unsigned_v<T>, "Type must be unsigned.");
  if (index < count) {
    index = static_cast<T>(capacity - static_cast<T>(count - index));
  } else {
    index = static_cast<T>(index - count);
  }
}

}  // namespace pw::containers::internal
