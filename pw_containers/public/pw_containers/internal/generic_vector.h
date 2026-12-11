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

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

#include "lib/stdcompat/utility.h"
#include "pw_assert/assert.h"
#include "pw_containers/internal/traits.h"
#include "pw_containers/ptr_iterator.h"
#include "pw_numeric/checked_arithmetic.h"
#include "pw_preprocessor/compiler.h"

namespace pw::containers::internal {

/// Base class for vectors.
///
/// This type does not depend on the type of the elements being stored in the
/// container.
///
/// @tparam SizeType Type for the size and capacity members. Determines the
///     maximum capacity of the vector.
template <typename SizeType>
class PW_ATTRIBUTE_OWNER GenericVectorBase {
 public:
  using size_type = SizeType;

  static_assert(std::is_unsigned_v<SizeType>, "SizeType must be unsigned.");

  // Size

  /// Checks if the vector is empty.
  [[nodiscard]] constexpr bool empty() const noexcept { return size() == 0; }

  /// Checks if the vector is full.
  [[nodiscard]] constexpr bool full() const noexcept {
    return size() == capacity();
  }

  /// Returns the number of elements in the vector.
  constexpr size_type size() const noexcept { return count_; }

  /// Returns the maximum number of elements in the vector.
  constexpr size_type capacity() const noexcept { return capacity_; }

 protected:
  // Functions used by vector implementations

  constexpr void MoveAssignIndices(GenericVectorBase& other) noexcept {
    capacity_ = cpp20::exchange(other.capacity_, static_cast<SizeType>(0));
    count_ = cpp20::exchange(other.count_, static_cast<SizeType>(0));
  }

  constexpr void SwapIndices(GenericVectorBase& other) noexcept {
    std::swap(capacity_, other.capacity_);
    std::swap(count_, other.count_);
  }

  constexpr void HandleResizedBuffer(size_type new_capacity) noexcept {
    capacity_ = new_capacity;
  }

 private:
  // Functions needed by GenericVector only
  template <typename Derived, typename ValueType, typename S>
  friend class GenericVector;

  explicit constexpr GenericVectorBase(size_type initial_capacity) noexcept
      : capacity_(initial_capacity), count_(0) {}

  size_type capacity_ = 0;
  size_type count_ = 0;
};

/// Generic array-based vector class.
///
/// Uses CRTP to access the underlying array and handle potentially resizing it.
/// Extended by pw::InlineVector and pw::DynamicVector.
template <typename Derived, typename ValueType, typename SizeType>
class PW_ATTRIBUTE_OWNER GenericVector : public GenericVectorBase<SizeType> {
 private:
  using Base = GenericVectorBase<SizeType>;

 public:
  using value_type = ValueType;
  using size_type = SizeType;
  using difference_type = ptrdiff_t;
  using reference = value_type&;
  using const_reference = const value_type&;
  using pointer = value_type*;
  using const_pointer = const value_type*;
  using iterator = containers::PtrIterator<GenericVector>;
  using const_iterator = containers::ConstPtrIterator<GenericVector>;
  using reverse_iterator = std::reverse_iterator<iterator>;
  using const_reverse_iterator = std::reverse_iterator<const_iterator>;

  // Copy/assign are implemented in derived classes.
  GenericVector(const GenericVector&) = delete;
  GenericVector(GenericVector&&) = delete;

  GenericVector& operator=(const GenericVector&) = delete;
  GenericVector&& operator=(GenericVector&&) = delete;

  // Size

  using Base::capacity;
  using Base::empty;
  using Base::size;

  // Infallible assign

  /// Sets the contents to `count` copies of `value`. Crashes if cannot fit.
  void assign(size_type count, const value_type& value) {
    PW_ASSERT(try_assign(count, value));
  }

  /// Sets the contents to copies of the items from the iterator. Crashes if
  /// cannot fit.
  template <typename It,
            int&...,
            typename = containers::internal::EnableIfInputIterator<It>>
  void assign(It start, It finish);

  /// Sets contents to copies of the items from the list. Crashes if cannot fit.
  void assign(const std::initializer_list<value_type>& list) {
    assign(list.begin(), list.end());
  }

  // Access

  /// Returns a reference to the element at specified location `index`, with
  /// bounds checking.
  ///
  /// Crashes if `index` is not within the range `[0, size())`.
  ///
  /// @param index The index of the element to access.
  /// @return Reference to the element.
  constexpr reference at(size_type index) PW_ATTRIBUTE_LIFETIME_BOUND {
    PW_ASSERT(index < size());
    return data()[index];
  }

  /// Returns a const reference to the element at specified location `index`,
  /// with bounds checking.
  ///
  /// Crashes if `index` is not within the range `[0, size())`.
  ///
  /// @param index The index of the element to access.
  /// @return Const reference to the element.
  constexpr const_reference at(size_type index) const
      PW_ATTRIBUTE_LIFETIME_BOUND {
    PW_ASSERT(index < size());
    return data()[index];
  }

  /// Returns a reference to the element at specified location `index`.
  ///
  /// @param index The index of the element to access.
  /// @return Reference to the element.
  constexpr reference operator[](size_type index) PW_ATTRIBUTE_LIFETIME_BOUND {
    PW_DASSERT(index < size());
    return data()[index];
  }

  /// Returns a const reference to the element at specified location `index`.
  ///
  /// @param index The index of the element to access.
  /// @return Const reference to the element.
  constexpr const_reference operator[](size_type index) const
      PW_ATTRIBUTE_LIFETIME_BOUND {
    PW_DASSERT(index < size());
    return data()[index];
  }

  /// Returns a reference to the first element in the vector.
  constexpr reference front() PW_ATTRIBUTE_LIFETIME_BOUND {
    PW_DASSERT(!empty());
    return data()[0];
  }

  /// Returns a const reference to the first element in the vector.
  constexpr const_reference front() const PW_ATTRIBUTE_LIFETIME_BOUND {
    PW_DASSERT(!empty());
    return data()[0];
  }

  /// Returns a reference to the last element in the vector.
  constexpr reference back() PW_ATTRIBUTE_LIFETIME_BOUND {
    PW_DASSERT(!empty());
    return data()[size() - 1];
  }

  /// Returns a const reference to the last element in the vector.
  constexpr const_reference back() const PW_ATTRIBUTE_LIFETIME_BOUND {
    PW_DASSERT(!empty());
    return data()[size() - 1];
  }

  /// Provides access to the valid data in a contiguous form.
  constexpr pointer data() noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    return derived().data();
  }
  constexpr const_pointer data() const noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    return derived().data();
  }

  // Iterate

  /// Returns an iterator to the beginning of the vector.
  constexpr iterator begin() noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    return iterator(data());
  }

  /// Returns a const iterator to the beginning of the vector.
  constexpr const_iterator begin() const noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    return cbegin();
  }

  /// Returns a const iterator to the beginning of the vector.
  constexpr const_iterator cbegin() const noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    return const_iterator(data());
  }

  /// Returns an iterator to the end of the vector.
  constexpr iterator end() noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    return iterator(data() + size());
  }

  /// Returns a const iterator to the end of the vector.
  constexpr const_iterator end() const noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    return cend();
  }

  /// Returns a const iterator to the end of the vector.
  constexpr const_iterator cend() const noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    return const_iterator(data() + size());
  }

  /// Returns a reverse iterator to the beginning of the reversed vector.
  constexpr reverse_iterator rbegin() noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    return reverse_iterator(end());
  }

  /// Returns a const reverse iterator to the beginning of the reversed vector.
  constexpr const_reverse_iterator rbegin() const noexcept
      PW_ATTRIBUTE_LIFETIME_BOUND {
    return crbegin();
  }

  /// Returns a const reverse iterator to the beginning of the reversed vector.
  constexpr const_reverse_iterator crbegin() const noexcept
      PW_ATTRIBUTE_LIFETIME_BOUND {
    return const_reverse_iterator(cend());
  }

  /// Returns a reverse iterator to the end of the reversed vector.
  constexpr reverse_iterator rend() noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    return reverse_iterator(begin());
  }

  /// Returns a const reverse iterator to the end of the reversed vector.
  constexpr const_reverse_iterator rend() const noexcept
      PW_ATTRIBUTE_LIFETIME_BOUND {
    return crend();
  }

  /// Returns a const reverse iterator to the end of the reversed vector.
  constexpr const_reverse_iterator crend() const noexcept
      PW_ATTRIBUTE_LIFETIME_BOUND {
    return const_reverse_iterator(cbegin());
  }

  // Infallible modify

  /// Removes all elements from the vector.
  constexpr void clear() noexcept {
    DestroyAll();
    Base::count_ = 0;
  }

  /// Erases the item at `pos`, which must be a dereferenceable iterator.
  iterator erase(const_iterator pos) PW_ATTRIBUTE_LIFETIME_BOUND {
    return erase(pos, pos + 1);
  }

  /// Erases the items in the range `[first, last)`. Does nothing if `first ==
  /// last`.
  iterator erase(const_iterator first, const_iterator last)
      PW_ATTRIBUTE_LIFETIME_BOUND;

  /// Appends the given element `value` to the end of the vector.
  ///
  /// Crashes if capacity is exceeded.
  ///
  /// @param value The element to append.
  void push_back(const value_type& value) { PW_ASSERT(try_push_back(value)); }

  /// Appends the given element `value` to the end of the vector using move
  /// semantics.
  ///
  /// Crashes if capacity is exceeded.
  ///
  /// @param value The element to append.
  void push_back(value_type&& value) {
    PW_ASSERT(try_push_back(std::move(value)));
  }

  /// Constructs an element in-place at the end of the vector.
  ///
  /// Crashes if capacity is exceeded.
  ///
  /// @param args Arguments to forward to the constructor of the element.
  template <typename... Args>
  void emplace_back(Args&&... args) {
    PW_ASSERT(try_emplace_back(std::forward<Args>(args)...));
  }

  /// Removes the last element of the vector.
  ///
  /// Crashes if the vector is empty.
  void pop_back();

  /// Constructs an item in place at `pos`. Crashes if the item cannot fit.
  ///
  /// @returns an iterator to the emplaced item.
  template <typename... Args>
  iterator emplace(const_iterator pos, Args&&... args)
      PW_ATTRIBUTE_LIFETIME_BOUND {
    std::optional<iterator> result =
        try_emplace(pos, std::forward<Args>(args)...);
    PW_ASSERT(result.has_value());
    return *result;
  }

  /// Inserts a copy of an item at `pos`. Crashes if the item cannot fit.
  ///
  /// @returns an iterator to the inserted item.
  iterator insert(const_iterator pos, const value_type& value)
      PW_ATTRIBUTE_LIFETIME_BOUND {
    std::optional<iterator> result = try_insert(pos, value);
    PW_ASSERT(result.has_value());
    return *result;
  }

  /// Inserts an item at `pos` using move semantics. Crashes if the item cannot
  /// fit.
  ///
  /// @returns an iterator to the inserted item.
  iterator insert(const_iterator pos, value_type&& value)
      PW_ATTRIBUTE_LIFETIME_BOUND {
    std::optional<iterator> result = try_insert(pos, std::move(value));
    PW_ASSERT(result.has_value());
    return *result;
  }

  /// Inserts `count` copies of `value` at `pos`. Crashes if the items cannot
  /// fit.
  ///
  /// @returns an iterator to the first inserted item.
  iterator insert(const_iterator pos, size_type count, const value_type& value)
      PW_ATTRIBUTE_LIFETIME_BOUND {
    std::optional<iterator> result = try_insert(pos, count, value);
    PW_ASSERT(result.has_value());
    return *result;
  }

  /// Inserts the contents of an iterator at `pos`. Crashes if the items cannot
  /// fit.
  ///
  /// @returns an iterator to the first inserted item.
  template <typename InputIt,
            typename = containers::internal::EnableIfInputIterator<InputIt>>
  iterator insert(const_iterator pos, InputIt first, InputIt last)
      PW_ATTRIBUTE_LIFETIME_BOUND;

  /// Inserts an initializer list at `pos`. Crashes if the items cannot fit.
  ///
  /// @returns an iterator to the first inserted item.
  iterator insert(const_iterator pos, std::initializer_list<value_type> ilist)
      PW_ATTRIBUTE_LIFETIME_BOUND {
    std::optional<iterator> result = try_insert(pos, ilist);
    PW_ASSERT(result.has_value());
    return *result;
  }

  /// Resizes the vector to contain `new_size` elements, default-initializing
  /// any new elements.
  ///
  /// Crashes if `new_size` exceeds capacity.
  ///
  /// @param new_size New size of the vector.
  void resize(size_type new_size) { resize(new_size, value_type()); }

  /// Resizes the vector to contain `new_size` elements, copy-initializing
  /// any new elements with `value`.
  ///
  /// Crashes if `new_size` exceeds capacity.
  ///
  /// @param new_size New size of the vector.
  /// @param value Value to initialize new elements with.
  void resize(size_type new_size, const value_type& value) {
    PW_ASSERT(try_resize(new_size, value));
  }

 protected:
  explicit constexpr GenericVector(size_type initial_capacity) noexcept
      : GenericVectorBase<SizeType>(initial_capacity) {}

  constexpr void DestroyAll() noexcept {
    if constexpr (!std::is_trivially_destructible_v<value_type>) {
      std::destroy_n(data(), size());
    }
  }

  // Fallible assign

  /// Attempts to replace the contents with `count` copies of `value`. If `count
  /// > capacity()` and allocation is supported, attempts to allocate to
  /// increase capacity. Does nothing if unable to accommodate `count` items.
  [[nodiscard]] bool try_assign(size_type count, const value_type& value);

  /// Replaces the container with copies of items from an iterator. Does nothing
  /// if unable to accommodate all items.
  ///
  /// `try_assign()` requires a forward iterator so that the capacity can be
  /// checked upfront to avoid partial assignments. Input iterators are only
  /// suitable for one pass, so could be exhausted by a `std::distance` check.
  template <typename It,
            int&...,
            typename = containers::internal::EnableIfForwardIterator<It>>
  [[nodiscard]] bool try_assign(It start, It finish);

  /// Replaces the container with copies of items from an initializer list. Does
  /// nothing if unable to accommodate all items.
  [[nodiscard]] bool try_assign(const std::initializer_list<value_type>& list) {
    return try_assign(list.begin(), list.end());
  }

  // Fallible modify

  /// Tries to construct an item in place at `pos`.
  ///
  /// @returns an `std::optional` iterator to the emplaced item. If unable to
  ///          accommodate the item, returns `std::nullopt` and the container is
  ///          left unchanged.
  template <typename... Args>
  [[nodiscard]] std::optional<iterator> try_emplace(const_iterator pos,
                                                    Args&&... args)
      PW_ATTRIBUTE_LIFETIME_BOUND;

  /// Tries to insert a copy of an item at `pos`.
  ///
  /// @returns an `std::optional` iterator to the inserted item. If unable to
  ///          accommodate the item, returns `std::nullopt` and the container is
  ///          left unchanged.
  [[nodiscard]] std::optional<iterator> try_insert(const_iterator pos,
                                                   const value_type& value)
      PW_ATTRIBUTE_LIFETIME_BOUND {
    return try_emplace(pos, value);
  }

  /// Tries to insert an item at `pos` using move semantics.
  ///
  /// @returns an `std::optional` iterator to the inserted item. If unable to
  ///          accommodate the item, returns `std::nullopt` and the container is
  ///          left unchanged.
  [[nodiscard]] std::optional<iterator> try_insert(const_iterator pos,
                                                   value_type&& value)
      PW_ATTRIBUTE_LIFETIME_BOUND {
    return try_emplace(pos, std::move(value));
  }

  /// Tries to insert `count` copies of `value` at `pos`.
  ///
  /// @returns an `std::optional` iterator to the first inserted item. If unable
  ///          to accommodate `count` items, returns `std::nullopt` and the
  ///          container is left unchanged.
  [[nodiscard]] std::optional<iterator> try_insert(const_iterator pos,
                                                   size_type count,
                                                   const value_type& value)
      PW_ATTRIBUTE_LIFETIME_BOUND;

  /// Tries to insert the contents of an iterator at `pos`.
  ///
  /// @returns an `std::optional` iterator to the first inserted item. If unable
  ///          to accommodate the items, returns `std::nullopt` and the
  ///          container is left unchanged.
  template <typename ForwardIt,
            typename = containers::internal::EnableIfForwardIterator<ForwardIt>>
  [[nodiscard]] std::optional<iterator> try_insert(const_iterator pos,
                                                   ForwardIt first,
                                                   ForwardIt last)
      PW_ATTRIBUTE_LIFETIME_BOUND;

  /// Tries to insert an initializer list at `pos`.
  ///
  /// @returns an `std::optional` iterator to the first inserted item. If unable
  ///          to accommodate the items, returns `std::nullopt` and the
  ///          container is left unchanged.
  [[nodiscard]] std::optional<iterator> try_insert(
      const_iterator pos, std::initializer_list<value_type> ilist)
      PW_ATTRIBUTE_LIFETIME_BOUND {
    return try_insert(pos, ilist.begin(), ilist.end());
  }

  /// Attempts to append the given element `value` to the end of the vector.
  ///
  /// @param value The element to append.
  /// @return `true` if successful, `false` otherwise.
  [[nodiscard]] bool try_push_back(const value_type& value) {
    return try_emplace_back(value);
  }

  /// Attempts to append the given element `value` to the end of the vector
  /// using move semantics.
  ///
  /// @param value The element to append.
  /// @return `true` if successful, `false` otherwise.
  [[nodiscard]] bool try_push_back(value_type&& value) {
    return try_emplace_back(std::move(value));
  }

  /// Attempts to construct an element in-place at the end of the vector.
  ///
  /// @param args Arguments to forward to the constructor of the element.
  /// @return `true` if successful, `false` otherwise.
  template <typename... Args>
  [[nodiscard]] bool try_emplace_back(Args&&... args);

  /// Attempts to resize the vector to contain `new_size` elements.
  ///
  /// @param new_size New size of the vector.
  /// @return `true` if successful, `false` otherwise.
  [[nodiscard]] bool try_resize(size_type new_size) {
    return try_resize(new_size, value_type());
  }

  /// Attempts to resize the vector to contain `new_size` elements,
  /// value-initializing new elements.
  ///
  /// @param new_size New size of the vector.
  /// @param value Value to initialize new elements with.
  /// @return `true` if successful, `false` otherwise.
  [[nodiscard]] bool try_resize(size_type new_size, const value_type& value);

  // Infallible assignment operators

  // NOLINTBEGIN(misc-unconventional-assign-operator);
  Derived& operator=(const std::initializer_list<value_type>& list) {
    assign(list);
    return derived();
  }

  template <typename T,
            typename = std::enable_if_t<!std::is_base_of_v<Derived, T>>,
            typename = containers::internal::EnableIfIterable<T>>
  Derived& operator=(const T& other) {
    assign(other.begin(), other.end());
    return derived();
  }
  // NOLINTEND(misc-unconventional-assign-operator);

 private:
  constexpr Derived& derived() { return static_cast<Derived&>(*this); }
  constexpr const Derived& derived() const {
    return static_cast<const Derived&>(*this);
  }

  // Creates an uninitialized slot of `new_items` at `insert_index`.
  bool ShiftRight(size_type insert_index, size_type new_items);

  // Make sure the container can hold count additional items.
  bool CheckCapacityAdd(size_type count) {
    size_type new_size;
    return CheckedAdd(size(), count, new_size) && CheckCapacity(new_size);
  }

  // Ensures that the container can hold at least this many elements.
  constexpr bool CheckCapacity(size_type new_size) {
    if constexpr (Derived::kFixedCapacity) {
      return new_size <= capacity();
    } else {
      return derived().try_reserve(new_size);
    }
  }

  // Appends items without checking the capacity. Capacity MUST be large enough.
  template <typename... Args>
  void EmplaceBackUnchecked(Args&&... args) {
    new (&data()[size()]) value_type(std::forward<Args>(args)...);
    ++Base::count_;
  }
};

// Function implementations

template <typename Derived, typename ValueType, typename SizeType>
template <typename It, int&..., typename>
void GenericVector<Derived, ValueType, SizeType>::assign(It start, It finish) {
  // Can't safely check std::distance for InputIterator, so use push_back().
  if constexpr (std::is_same_v<
                    typename std::iterator_traits<It>::iterator_category,
                    std::input_iterator_tag>) {
    clear();
    while (start != finish) {
      push_back(*start);
      ++start;
    }
  } else {
    PW_ASSERT(try_assign(start, finish));
  }
}

template <typename Derived, typename ValueType, typename SizeType>
bool GenericVector<Derived, ValueType, SizeType>::try_assign(
    size_type count, const value_type& value) {
  if (!CheckCapacity(count)) {
    return false;
  }
  clear();
  Base::count_ = count;
  std::uninitialized_fill_n(data(), count, value);
  return true;
}

template <typename Derived, typename ValueType, typename SizeType>
template <typename It, int&..., typename>
bool GenericVector<Derived, ValueType, SizeType>::try_assign(It start,
                                                             It finish) {
  // Requires at least a forward iterator to safely check std::distance.
  static_assert(std::is_convertible_v<
                typename std::iterator_traits<It>::iterator_category,
                std::forward_iterator_tag>);
  const auto items = std::distance(start, finish);
  PW_DASSERT(items >= 0);
  if (static_cast<std::make_unsigned_t<decltype(items)>>(items) >
      std::numeric_limits<size_type>::max()) {
    return false;
  }
  const size_type count = static_cast<size_type>(items);
  if (!CheckCapacity(count)) {
    return false;
  }

  clear();
  Base::count_ = count;
  std::uninitialized_copy(start, finish, data());
  return true;
}

template <typename Derived, typename ValueType, typename SizeType>
template <typename... Args>
bool GenericVector<Derived, ValueType, SizeType>::try_emplace_back(
    Args&&... args) {
  if (!CheckCapacityAdd(1)) {
    return false;
  }
  EmplaceBackUnchecked(std::forward<Args>(args)...);
  return true;
}

template <typename Derived, typename ValueType, typename SizeType>
void GenericVector<Derived, ValueType, SizeType>::pop_back() {
  PW_ASSERT(!empty());
  if constexpr (!std::is_trivially_destructible_v<value_type>) {
    std::destroy_at(&back());
  }
  --Base::count_;
}

template <typename Derived, typename ValueType, typename SizeType>
bool GenericVector<Derived, ValueType, SizeType>::try_resize(
    size_type new_size, const value_type& value) {
  if (size() < new_size) {
    if (!CheckCapacity(new_size)) {
      return false;
    }
    const size_type new_items = static_cast<size_type>(new_size - size());
    std::uninitialized_fill_n(data() + size(), new_items, value);
    Base::count_ = new_size;
  } else {
    while (size() > new_size) {
      pop_back();
    }
  }
  return true;
}

template <typename Derived, typename ValueType, typename SizeType>
typename GenericVector<Derived, ValueType, SizeType>::iterator
GenericVector<Derived, ValueType, SizeType>::erase(const_iterator first,
                                                   const_iterator last) {
  PW_DASSERT(first >= cbegin());
  PW_DASSERT(first <= last);
  PW_DASSERT(last <= cend());
  pointer first_ptr = data() + (first - cbegin());
  pointer last_ptr = data() + (last - cbegin());
  if (first_ptr == last_ptr) {
    return iterator(first_ptr);
  }

  pointer old_end = data() + size();
  pointer new_end;
  if constexpr (std::is_move_assignable_v<value_type>) {
    new_end = std::move(last_ptr, old_end, first_ptr);
  } else {
    new_end = std::copy(last_ptr, old_end, first_ptr);
  }
  if constexpr (!std::is_trivially_destructible_v<value_type>) {
    std::destroy(new_end, old_end);
  }
  Base::count_ = static_cast<size_type>(new_end - data());
  return iterator(first_ptr);
}

template <typename Derived, typename ValueType, typename SizeType>
template <typename... Args>
std::optional<typename GenericVector<Derived, ValueType, SizeType>::iterator>
GenericVector<Derived, ValueType, SizeType>::try_emplace(const_iterator pos,
                                                         Args&&... args) {
  PW_DASSERT(pos >= cbegin());
  PW_DASSERT(pos <= cend());
  const size_type index = static_cast<size_type>(pos - cbegin());
  if (!ShiftRight(index, 1)) {
    return std::nullopt;
  }
  pointer insert_ptr = data() + index;
  new (insert_ptr) value_type(std::forward<Args>(args)...);
  return iterator(insert_ptr);
}

template <typename Derived, typename ValueType, typename SizeType>
bool GenericVector<Derived, ValueType, SizeType>::ShiftRight(
    const size_type insert_index, size_type new_items) {
  if (!CheckCapacityAdd(new_items)) {
    return false;
  }

  const size_type items_after = static_cast<size_type>(size() - insert_index);
  pointer original_end = data() + size();
  Base::count_ = static_cast<size_type>(Base::count_ + new_items);
  pointer new_end = data() + size();

  const size_type move_to_new_slots = std::min(new_items, items_after);
  if constexpr (std::is_move_constructible_v<value_type>) {
    std::uninitialized_move(original_end - move_to_new_slots,
                            original_end,
                            new_end - move_to_new_slots);
  } else {
    std::uninitialized_copy(original_end - move_to_new_slots,
                            original_end,
                            new_end - move_to_new_slots);
  }

  const size_type move_to_existing_slots =
      static_cast<size_type>(items_after - move_to_new_slots);
  pointer insert_ptr = data() + insert_index;
  if constexpr (std::is_move_assignable_v<value_type>) {
    std::move_backward(
        insert_ptr, insert_ptr + move_to_existing_slots, original_end);
  } else {
    std::copy_backward(
        insert_ptr, insert_ptr + move_to_existing_slots, original_end);
  }

  if constexpr (!std::is_trivially_destructible_v<value_type>) {
    std::destroy(insert_ptr, std::min(insert_ptr + new_items, original_end));
  }
  return true;
}

template <typename Derived, typename ValueType, typename SizeType>
std::optional<typename GenericVector<Derived, ValueType, SizeType>::iterator>
GenericVector<Derived, ValueType, SizeType>::try_insert(
    const_iterator pos, size_type count, const value_type& value) {
  PW_DASSERT(pos >= cbegin());
  PW_DASSERT(pos <= cend());
  const size_type index = static_cast<size_type>(pos - cbegin());
  if (count == 0) {
    return iterator(data() + index);
  }
  if (!ShiftRight(index, count)) {
    return std::nullopt;
  }

  pointer insert_ptr = data() + index;
  std::uninitialized_fill_n(insert_ptr, count, value);
  return iterator(insert_ptr);
}

template <typename Derived, typename ValueType, typename SizeType>
template <typename InputIt, typename>
typename GenericVector<Derived, ValueType, SizeType>::iterator
GenericVector<Derived, ValueType, SizeType>::insert(const_iterator pos,
                                                    InputIt first,
                                                    InputIt last) {
  // Can't safely check std::distance for InputIterator.
  if constexpr (std::is_same_v<
                    typename std::iterator_traits<InputIt>::iterator_category,
                    std::input_iterator_tag>) {
    PW_DASSERT(pos >= cbegin());
    PW_DASSERT(pos <= cend());
    const size_type first_index = static_cast<size_type>(pos - cbegin());
    if constexpr (std::is_move_constructible_v<value_type> &&
                  std::is_move_assignable_v<value_type>) {
      const size_type old_size = size();
      while (first != last) {
        push_back(*first);
        ++first;
      }
      std::rotate(data() + first_index, data() + old_size, data() + size());
    } else {
      size_type insert_index = first_index;
      while (first != last) {
        emplace(cbegin() + insert_index, *first);
        ++first;
        ++insert_index;
      }
    }
    return begin() + first_index;
  } else {
    std::optional<iterator> result = try_insert(pos, first, last);
    PW_ASSERT(result.has_value());
    return *result;
  }
}

template <typename Derived, typename ValueType, typename SizeType>
template <typename ForwardIt, typename>
std::optional<typename GenericVector<Derived, ValueType, SizeType>::iterator>
GenericVector<Derived, ValueType, SizeType>::try_insert(const_iterator pos,
                                                        ForwardIt first,
                                                        ForwardIt last) {
  static_assert(std::is_convertible_v<
                typename std::iterator_traits<ForwardIt>::iterator_category,
                std::forward_iterator_tag>);
  PW_DASSERT(pos >= cbegin());
  PW_DASSERT(pos <= cend());
  const auto distance = std::distance(first, last);
  PW_DASSERT(distance >= 0);
  if (static_cast<std::make_unsigned_t<decltype(distance)>>(distance) >
      std::numeric_limits<size_type>::max()) {
    return std::nullopt;
  }
  const size_type count = static_cast<size_type>(distance);

  const size_type index = static_cast<size_type>(pos - cbegin());
  if (count == 0) {
    return iterator(data() + index);
  }
  if (!ShiftRight(index, count)) {
    return std::nullopt;
  }

  pointer insert_ptr = data() + index;
  std::uninitialized_copy_n(first, count, insert_ptr);
  return iterator(insert_ptr);
}

// Compare

template <typename LhsDerived,
          typename RhsDerived,
          typename ValueType,
          typename LhsSizeType,
          typename RhsSizeType>
constexpr bool operator==(
    const GenericVector<LhsDerived, ValueType, LhsSizeType>& lhs,
    const GenericVector<RhsDerived, ValueType, RhsSizeType>& rhs) {
  return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end());
}

template <typename LhsDerived,
          typename RhsDerived,
          typename ValueType,
          typename LhsSizeType,
          typename RhsSizeType>
constexpr bool operator!=(
    const GenericVector<LhsDerived, ValueType, LhsSizeType>& lhs,
    const GenericVector<RhsDerived, ValueType, RhsSizeType>& rhs) {
  return !(lhs == rhs);
}

template <typename LhsDerived,
          typename RhsDerived,
          typename ValueType,
          typename LhsSizeType,
          typename RhsSizeType>
constexpr bool operator<(
    const GenericVector<LhsDerived, ValueType, LhsSizeType>& lhs,
    const GenericVector<RhsDerived, ValueType, RhsSizeType>& rhs) {
  return std::lexicographical_compare(
      lhs.begin(), lhs.end(), rhs.begin(), rhs.end());
}

template <typename LhsDerived,
          typename RhsDerived,
          typename ValueType,
          typename LhsSizeType,
          typename RhsSizeType>
constexpr bool operator<=(
    const GenericVector<LhsDerived, ValueType, LhsSizeType>& lhs,
    const GenericVector<RhsDerived, ValueType, RhsSizeType>& rhs) {
  return !(rhs < lhs);
}

template <typename LhsDerived,
          typename RhsDerived,
          typename ValueType,
          typename LhsSizeType,
          typename RhsSizeType>
constexpr bool operator>(
    const GenericVector<LhsDerived, ValueType, LhsSizeType>& lhs,
    const GenericVector<RhsDerived, ValueType, RhsSizeType>& rhs) {
  return rhs < lhs;
}

template <typename LhsDerived,
          typename RhsDerived,
          typename ValueType,
          typename LhsSizeType,
          typename RhsSizeType>
constexpr bool operator>=(
    const GenericVector<LhsDerived, ValueType, LhsSizeType>& lhs,
    const GenericVector<RhsDerived, ValueType, RhsSizeType>& rhs) {
  return !(lhs < rhs);
}

}  // namespace pw::containers::internal
