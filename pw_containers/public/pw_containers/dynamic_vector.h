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

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

#include "pw_allocator/allocator.h"
#include "pw_assert/assert.h"
#include "pw_containers/internal/generic_vector.h"
#include "pw_numeric/saturating_arithmetic.h"
#include "pw_preprocessor/compiler.h"

namespace pw {

/// @module{pw_containers}

/// @defgroup pw_containers_vectors Vectors
/// @{

/// Array-backed list similar to `std::vector`, but optimized for embedded.
///
/// Key features of `pw::DynamicVector`.
///
/// - Uses a `pw::Allocator` for memory operations.
/// - Provides the `std::vector` API, but adds `try_*` versions of
///   operations that crash on allocation failure.
///   - `assign()` & `try_assign()`
///   - `push_back()` & `try_push_back()`
///   - `emplace_back()` & `try_emplace_back()`
///   - `insert()` & `try_insert()`
///   - `emplace()` & `try_emplace()`
///   - `resize()` & `try_resize()`
/// - Offers `reserve()`/`try_reserve()`,
///   `reserve_exact()`/`try_reserve_exact()`, and `shrink_to_fit()` to manage
///   memory usage.
/// - Never allocates in the constructor. `constexpr` constructible.
/// - Compact representation when used with a `size_type` of `uint8_t` or
///   `uint16_t`.
/// - Uses `pw::Allocator::Resize()` when possible to maximize efficiency.
///
/// @warning The container's allocator MUST outlive the container, unless one of
/// the following steps is taken:
/// - Call `reset()` to free all memory, including the underlying buffer, and
///   make no further modifications to the container.
/// - Assign from a container with a different allocator (e.g. `NullAllocator`)
///   before the first allocator goes out of scope.
///
/// @warning Calling `clear()` is NOT sufficient; an empty container may still
/// hold a pointer to an allocated buffer.
template <typename ValueType, typename SizeType = uint16_t>
class PW_ATTRIBUTE_OWNER DynamicVector
    : public containers::internal::GenericVector<
          DynamicVector<ValueType, SizeType>,
          ValueType,
          SizeType> {
 private:
  using Base = containers::internal::
      GenericVector<DynamicVector<ValueType, SizeType>, ValueType, SizeType>;

 public:
  using typename Base::const_iterator;
  using typename Base::const_pointer;
  using typename Base::const_reference;
  using typename Base::const_reverse_iterator;
  using typename Base::difference_type;
  using typename Base::iterator;
  using typename Base::pointer;
  using typename Base::reference;
  using typename Base::reverse_iterator;
  using typename Base::size_type;
  using typename Base::value_type;

  using Base::try_assign;
  using Base::try_emplace;
  using Base::try_emplace_back;
  using Base::try_insert;
  using Base::try_push_back;
  using Base::try_resize;

  using allocator_type = Allocator;

  /// Constructs an empty `DynamicVector`. No memory is allocated.
  ///
  /// Since allocations can fail, initialization in the constructor is not
  /// supported.
  explicit constexpr DynamicVector(Allocator& allocator
                                   PW_ATTRIBUTE_LIFETIME_BOUND) noexcept
      : Base(0), allocator_(&allocator), buffer_(nullptr) {}

  DynamicVector(const DynamicVector&) = delete;
  DynamicVector& operator=(const DynamicVector&) = delete;

  /// Move construction/assignment is supported since it cannot fail. Copy
  /// construction/assignment is not supported. Can use
  /// `assign()`/`try_assign()` instead.
  constexpr DynamicVector(DynamicVector&& other) noexcept
      : Base(0), allocator_(other.allocator_), buffer_(other.buffer_) {
    other.buffer_ = nullptr;  // clear other's buffer_, but not its allocator_
    Base::MoveAssignIndices(other);
  }

  DynamicVector& operator=(DynamicVector&& other) noexcept;

  ~DynamicVector();

  /// Returns a pointer to the underlying array serving as element storage.
  ///
  /// The pointer is such that `[data(), data() + size())` is a valid range.
  ///
  /// @returns A pointer to the first element, or `nullptr` if no buffer is
  /// allocated.
  pointer data() noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    return std::launder(reinterpret_cast<pointer>(buffer_));
  }

  /// Returns a const pointer to the underlying array serving as element
  /// storage.
  ///
  /// @returns A const pointer to the first element, or `nullptr` if no buffer
  /// is allocated.
  const_pointer data() const noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    return std::launder(reinterpret_cast<const_pointer>(buffer_));
  }

  /// Attempts to increase `capacity()` to at least `new_capacity`, allocating
  /// memory if needed. Does nothing if `new_capacity` is less than or equal to
  /// `capacity()`. Iterators are invalidated if allocation occurs.
  ///
  /// `try_reserve` may increase the capacity to be larger than `new_capacity`,
  /// with the same behavior as if the size were increased to `new_capacity`.
  /// To increase the capacity to a precise value, use `try_reserve_exact()`.
  ///
  /// @returns true if allocation succeeded or `capacity()` was already large
  /// enough; false if allocation failed
  [[nodiscard]] bool try_reserve(size_type new_capacity);

  /// Increases `capacity()` to at least `new_capacity`. Crashes on failure.
  void reserve(size_type new_capacity) { PW_ASSERT(try_reserve(new_capacity)); }

  /// Attempts to increase `capacity()` to `new_capacity`, allocating memory if
  /// needed. Does nothing if `new_capacity` is less than or equal to
  /// `capacity()`.
  ///
  /// This differs from `try_reserve()`, which may reserve space for more than
  /// `new_capacity`.
  ///
  /// @returns true if allocation succeeded or `capacity()` was already large
  /// enough; false if allocation failed
  [[nodiscard]] bool try_reserve_exact(size_type new_capacity) {
    return new_capacity <= Base::capacity() || IncreaseCapacity(new_capacity);
  }

  /// Increases `capacity()` to exactly `new_capacity`. Crashes on failure.
  void reserve_exact(size_type new_capacity) {
    PW_ASSERT(try_reserve_exact(new_capacity));
  }

  /// Attempts to reduce `capacity()` to `size()`. Always succeeds when the
  /// container is empty, but is not guaranteed to succeed otherwise.
  void shrink_to_fit();

  /// @brief Clears the vector and deallocates its buffer.
  ///
  /// `reset()` destroys all elements and deallocates the underlying buffer,
  /// returning the container to a state where it uses no memory. This is
  /// equivalent to calling `clear()` and `shrink_to_fit()`.
  ///
  /// After calling `reset()`, the container can be reused, but if the
  /// allocator has been destroyed, it must not be used for any operations
  /// that require allocation (including destruction if it still held items).
  void reset() {
    Base::clear();
    DeallocateBuffer();
  }

  constexpr size_type max_size() const noexcept {
    return std::numeric_limits<size_type>::max();
  }

  /// Returns the vector's allocator.
  constexpr allocator_type& get_allocator() const { return *allocator_; }

  /// Swaps the contents of two vectors. No allocations occur.
  void swap(DynamicVector& other) noexcept {
    Base::SwapIndices(other);
    std::swap(allocator_, other.allocator_);
    std::swap(buffer_, other.buffer_);
  }

 private:
  friend Base;

  static constexpr bool kFixedCapacity = false;  // uses dynamic allocation

  // Hide full() since the capacity can grow.
  using Base::full;

  [[nodiscard]] bool IncreaseCapacity(size_type new_capacity);

  size_type GetNewCapacity(const size_type new_size) {
    // For the initial allocation, allocate at least 4 words worth of items.
    if (Base::capacity() == 0) {
      return std::max(size_type{4 * sizeof(void*) / sizeof(value_type)},
                      new_size);
    }
    // Double the capacity. May introduce other allocation policies later.
    return std::max(mul_sat(Base::capacity(), size_type{2}), new_size);
  }

  bool ReallocateBuffer(size_type new_capacity);

  void DeallocateBuffer() {
    allocator_->Deallocate(buffer_);
    buffer_ = nullptr;
    Base::HandleResizedBuffer(0);
  }

  Allocator* allocator_;
  std::byte* buffer_;  // raw array for in-place construction and destruction
};

template <typename ValueType, typename SizeType>
DynamicVector<ValueType, SizeType>&
DynamicVector<ValueType, SizeType>::operator=(DynamicVector&& other) noexcept {
  if (this == &other) {
    return *this;
  }
  Base::DestroyAll();
  allocator_->Deallocate(buffer_);

  allocator_ = other.allocator_;  // The other vector keeps its allocator
  buffer_ = std::exchange(other.buffer_, nullptr);

  Base::MoveAssignIndices(other);
  return *this;
}

template <typename ValueType, typename SizeType>
DynamicVector<ValueType, SizeType>::~DynamicVector() {
  Base::DestroyAll();
  allocator_->Deallocate(buffer_);
}

template <typename ValueType, typename SizeType>
bool DynamicVector<ValueType, SizeType>::try_reserve(size_type new_capacity) {
  return new_capacity <= Base::capacity() ||
         IncreaseCapacity(GetNewCapacity(new_capacity)) ||
         IncreaseCapacity(new_capacity);
}

template <typename ValueType, typename SizeType>
bool DynamicVector<ValueType, SizeType>::IncreaseCapacity(
    size_type new_capacity) {
  // Try resizing the existing array.
  if (buffer_ != nullptr &&
      allocator_->Resize(buffer_, new_capacity * sizeof(value_type))) {
    Base::HandleResizedBuffer(new_capacity);
    return true;
  }

  // Allocate a new array and move items to it.
  return ReallocateBuffer(new_capacity);
}

template <typename ValueType, typename SizeType>
void DynamicVector<ValueType, SizeType>::shrink_to_fit() {
  if (Base::size() == Base::capacity()) {
    return;  // Nothing to do; vector is full or buffer_ is nullptr
  }

  if (Base::empty()) {  // Empty vector, but a buffer_ is allocated; free it
    DeallocateBuffer();
    return;
  }

  // Attempt to shrink the buffer if possible, and reallocate it if needed.
  if (allocator_->Resize(buffer_, Base::size() * sizeof(value_type))) {
    Base::HandleResizedBuffer(Base::size());
  } else {
    ReallocateBuffer(Base::size());
  }
}

template <typename ValueType, typename SizeType>
bool DynamicVector<ValueType, SizeType>::ReallocateBuffer(
    size_type new_capacity) {
  std::byte* new_buffer = static_cast<std::byte*>(
      allocator_->Allocate(allocator::Layout::Of<value_type[]>(new_capacity)));
  if (new_buffer == nullptr) {
    return false;
  }

  pointer dest = std::launder(reinterpret_cast<pointer>(new_buffer));

  if constexpr (std::is_move_constructible_v<value_type>) {
    std::uninitialized_move(data(), data() + Base::size(), dest);
  } else {  // if it can't be moved, try copying
    std::uninitialized_copy(data(), data() + Base::size(), dest);
  }

  Base::DestroyAll();

  allocator_->Deallocate(buffer_);
  buffer_ = new_buffer;

  Base::HandleResizedBuffer(new_capacity);
  return true;
}

}  // namespace pw
