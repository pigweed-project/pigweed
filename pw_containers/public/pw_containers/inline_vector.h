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
#include <initializer_list>
#include <limits>
#include <utility>

#include "pw_containers/internal/generic_vector.h"
#include "pw_containers/internal/raw_storage.h"
#include "pw_preprocessor/compiler.h"

namespace pw {
namespace containers::internal {

// Forward declarations.
template <typename T, typename SizeType, size_t kCapacity>
class PW_ATTRIBUTE_OWNER BasicInlineVectorImpl;

}  // namespace containers::internal

/// @module{pw_containers}

/// @addtogroup pw_containers_vectors
/// @{

/// Size-parameterized `InlineVector` alias that allows specifying the size type
/// (e.g. `uint8_t`, `uint16_t`, `uint32_t`).
template <typename ValueType,
          typename SizeType,
          size_t kCapacity = containers::internal::kGenericSized>
using BasicInlineVector =
    containers::internal::BasicInlineVectorImpl<ValueType, SizeType, kCapacity>;

/// The `InlineVector` class is similar to the STL's `std::inplace_vector` (or
/// `std::vector`), except it is backed by a fixed-size buffer.
/// `InlineVector`s must be declared with an explicit maximum size (e.g.
/// `InlineVector<int, 10>`) but vectors can be used and referred to without
/// the max size template parameter (e.g. `InlineVector<int>`).
///
/// To allow referring to a `pw::InlineVector` without an explicit maximum size,
/// all `InlineVector` classes inherit from a `RawStorage` class, which in turn
/// inherits from `InlineVector<T>`, which stores the maximum size in a
/// variable. This allows `InlineVector`s to be used without having to know
/// their maximum size at compile time. It also keeps code size small since
/// function implementations are shared for all maximum sizes.
///
/// An `InlineVector` cannot increase its capacity. Unlike `pw::Vector`, which
/// silently drops elements when full, any `InlineVector` operations that would
/// exceed the capacity (e.g. `assign`, `push_back`, `emplace_back`, `insert`,
/// `resize`) fail a `PW_ASSERT`. Callers can check `full()` or `size() <
/// max_size()` before adding items.
template <typename T, size_t kCapacity = containers::internal::kGenericSized>
using InlineVector = BasicInlineVector<T, uint16_t, kCapacity>;

/// @}

namespace containers::internal {

template <typename ValueType, typename SizeType, size_t kCapacity>
class BasicInlineVectorImpl
    : public RawStorage<
          BasicInlineVectorImpl<ValueType, SizeType, kGenericSized>,
          ValueType,
          kCapacity> {
 private:
  using Base = BasicInlineVectorImpl<ValueType, SizeType, kGenericSized>;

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

  static_assert(kCapacity <= std::numeric_limits<size_type>::max(),
                "Capacity exceeds size_type maximum.");

  /// Constructs with zero elements.
  constexpr BasicInlineVectorImpl() noexcept = default;

  /// Constructs with `count` copies of `value`.
  BasicInlineVectorImpl(size_type count, const_reference value) {
    Base::assign(count, value);
  }

  /// Constructs with `count` default-initialized elements.
  explicit BasicInlineVectorImpl(size_type count)
      : BasicInlineVectorImpl(count, value_type()) {}

  /// Copy constructs from an iterator.
  template <typename InputIterator,
            typename = EnableIfInputIterator<InputIterator>>
  BasicInlineVectorImpl(InputIterator start, InputIterator finish) {
    Base::assign(start, finish);
  }

  /// Copy constructs for matching capacity.
  BasicInlineVectorImpl(const BasicInlineVectorImpl& other) { *this = other; }

  /// Copy constructs for mismatched capacity.
  ///
  /// Note that this will result in a crash if `other.size() > max_size()`.
  template <size_t kOtherCapacity>
  BasicInlineVectorImpl(
      const BasicInlineVectorImpl<ValueType, SizeType, kOtherCapacity>& other) {
    *this = other;
  }

  /// Move constructs for matching capacity.
  BasicInlineVectorImpl(BasicInlineVectorImpl&& other) noexcept {
    *this = std::move(other);
  }

  /// Move constructs for mismatched capacity.
  template <size_t kOtherCapacity>
  BasicInlineVectorImpl(
      BasicInlineVectorImpl<ValueType, SizeType, kOtherCapacity>&&
          other) noexcept {
    *this = std::move(other);
  }

  /// Copy constructs from an initializer list.
  BasicInlineVectorImpl(const std::initializer_list<value_type>& list) {
    *this = list;
  }

  /// Copy constructor for arbitrary iterables.
  template <typename T, typename = EnableIfIterable<T>>
  BasicInlineVectorImpl(const T& other) {
    *this = other;
  }

  // Assignment operators
  //
  // These operators delegate to the base class implementations in order to
  // maximize code reuse. The wrappers are required so that `operator=`
  // returns the correct type of reference.
  //
  // The `static_cast`s below are unfortunately necessary: without them,
  // overload resolution prefers to use the "iterable" operators rather than
  // upcast the RHS.

  /// Copy assigns from `list`.
  BasicInlineVectorImpl& operator=(
      const std::initializer_list<value_type>& list) {
    Base::operator=(list);
    return *this;
  }

  /// Copy assigns for matching capacity.
  BasicInlineVectorImpl& operator=(const BasicInlineVectorImpl& other) {
    Base::operator=(static_cast<const Base&>(other));
    return *this;
  }

  /// Copy assigns for mismatched capacity.
  ///
  /// Note that this will result in a crash if `other.size() > max_size()`.
  template <size_t kOtherCapacity>
  BasicInlineVectorImpl& operator=(
      const BasicInlineVectorImpl<ValueType, SizeType, kOtherCapacity>& other) {
    Base::operator=(static_cast<const Base&>(other));
    return *this;
  }

  /// Move assigns for matching capacity.
  BasicInlineVectorImpl& operator=(BasicInlineVectorImpl&& other) noexcept {
    Base::operator=(static_cast<Base&&>(std::move(other)));
    return *this;
  }

  /// Move assigns for mismatched capacity.
  template <size_t kOtherCapacity>
  BasicInlineVectorImpl& operator=(
      BasicInlineVectorImpl<ValueType, SizeType, kOtherCapacity>&&
          other) noexcept {
    Base::operator=(static_cast<Base&&>(std::move(other)));
    return *this;
  }

  template <typename T, typename = EnableIfIterable<T>>
  BasicInlineVectorImpl& operator=(const T& other) {
    Base::operator=(other);
    return *this;
  }

  // Size

  static constexpr size_type max_size() noexcept { return capacity(); }
  static constexpr size_type capacity() noexcept {
    return static_cast<size_type>(kCapacity);
  }
};

// Defines the generic-sized BasicInlineVectorImpl<T> specialization, which
// serves as the base class for BasicInlineVectorImpl<T> of any capacity.
//
// Except for constructors and destructors, all other methods should be
// implemented on this generic-sized specialization.
//
// NOTE: this size-polymorphic base class must not be used inside of
// ``std::unique_ptr`` or ``delete``.
template <typename ValueType, typename SizeType>
class BasicInlineVectorImpl<ValueType, SizeType, kGenericSized>
    : public GenericVector<
          BasicInlineVectorImpl<ValueType, SizeType, kGenericSized>,
          ValueType,
          SizeType> {
 private:
  using Base =
      GenericVector<BasicInlineVectorImpl<ValueType, SizeType, kGenericSized>,
                    ValueType,
                    SizeType>;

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

  // Polymorphic-sized `pw::InlineVector<T>` may not be constructed directly.
  BasicInlineVectorImpl() = delete;

  BasicInlineVectorImpl& operator=(const BasicInlineVectorImpl& other) {
    if (this != &other) {
      Base::assign(other.begin(), other.end());
    }
    return *this;
  }

  BasicInlineVectorImpl& operator=(BasicInlineVectorImpl&& other) noexcept {
    if (this != &other) {
      Base::clear();
      for (auto&& item : other) {
        Base::emplace_back(std::move(item));
      }
      other.clear();
    }
    return *this;
  }

  using Base::operator=;

  size_type max_size() const noexcept { return Base::capacity(); }

  // The underlying RawStorage is not part of the generic-sized class. It is
  // provided in the derived class from which this instance was constructed. To
  // access the data, down-cast this to a known max size specialization, and
  // return the RawStorage's data, which is the same for all sizes.
  pointer data() noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    return static_cast<Derived<0>*>(this)->data();
  }
  const_pointer data() const noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    return static_cast<const Derived<0>*>(this)->data();
  }

 protected:
  constexpr BasicInlineVectorImpl(size_type capacity) noexcept
      : Base(capacity) {}

  // Polymorphic-sized `pw::InlineVector<T>` may not be used with `unique_ptr`
  // or `delete`. `delete` could be supported using C++20's destroying delete.
  ~BasicInlineVectorImpl() = default;

  template <size_t kCapacity>
  using Derived =
      RawStorage<BasicInlineVectorImpl<ValueType, SizeType, kGenericSized>,
                 ValueType,
                 kCapacity>;

 private:
  friend Base;

  static constexpr bool kFixedCapacity = true;  // uses static allocation
};

}  // namespace containers::internal
}  // namespace pw
