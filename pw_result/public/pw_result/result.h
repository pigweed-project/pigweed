// Copyright 2022 The Pigweed Authors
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
//
// -----------------------------------------------------------------------------
// File: result.h
// -----------------------------------------------------------------------------
//
// A `Result<T, StatusType>` represents a union of a `StatusType` object
// (defaulting to `pw::Status`) and an object of type `T`. The
// `Result<T, StatusType>` will either contain an object of type `T` (indicating
// a successful operation), or an error status explaining why such a value is
// not present.
//
// In general, check the success of an operation returning a `Result<T>` like
// you would a `pw::Status` by using the `ok()` member function.
//
// Example:
//
//   Result<Foo> result = Calculation();
//   if (result.ok()) {
//     result->DoSomethingCool();
//   } else {
//     PW_LOG_ERROR("Calculation failed: %s", result.status().str());
//   }
#pragma once

#if defined(__cpp_impl_three_way_comparison) && __has_include(<compare>)
#include <compare>  // IWYU pragma: export
#endif  // defined(__cpp_impl_three_way_comparison) && __has_include(<compare>)

#include <cstddef>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>  // IWYU pragma: export
#include <string>    // IWYU pragma: keep
#include <type_traits>
#include <utility>

#include "pw_assert/assert.h"
#include "pw_polyfill/language_feature_macros.h"
#include "pw_preprocessor/compiler.h"
#include "pw_result/internal/result_internal.h"
#include "pw_status/status.h"
#include "pw_status/status_base.h"

namespace pw {

namespace internal {

template <typename T, typename StatusType>
constexpr T&& ConvertToValue(Result<T, StatusType>& result) noexcept;

}  // namespace internal

/// @module{pw_result}

/// Status type used by `pw::Optional<T>` (`pw::Result<T, pw::HasValue>`) to
/// indicate whether a value is present (`ok() == true`).
// Status messages are disabled so `pw::Optional<T>` stays the size of
// `std::optional<T>`. Messages may be enabled in the future.
class [[nodiscard]] HasValue final
    : public StatusBase<HasValue,
                        internal_result::HasValueCode::kHasValue,
                        StatusMessages::kDisabled> {
  using Base = StatusBase<HasValue,
                          internal_result::HasValueCode::kHasValue,
                          StatusMessages::kDisabled>;

 public:
  using typename Base::Code;

  static constexpr Code kEmpty = Code::kEmpty;
  static constexpr Code kHasValue = Code::kHasValue;

  /// Constructs a `HasValue` status indicating that a value is present
  /// (`ok() == true`).
  constexpr HasValue() noexcept = default;

  /// Explicitly constructs a `HasValue` status from `HasValue::kEmpty` or
  /// `HasValue::kHasValue`.
  explicit constexpr HasValue(Code code) noexcept : Base(code) {}
};

/// `pw::Optional<T>` is an alias for `pw::Result<T, pw::HasValue>` that
/// represents an optional value without a `pw::Status` error code.
///
/// It provides a `std::optional`-compatible interface while sharing
/// `pw::Result`'s implementation and extensions (such as `ok()` and
/// `PW_TRY_ASSIGN`). Unlike `std::optional`, calling `value()` on an empty
/// `pw::Optional` triggers a `PW_ASSERT` rather than throwing
/// `std::bad_optional_access`.
template <typename T>
using Optional = Result<T, HasValue>;

/// Error propagation primitive: value or error status.
///
/// The `pw::Result<T, StatusType>` class template is a union of a `StatusType`
/// object (`pw::Status` by default) and an object of type `T`.
/// `Result<T, StatusType>` models an object that is either a usable object, or
/// an error status (of type `StatusType`) explaining why such an object is not
/// present. It is typically the return value of a function which may fail.
///
/// To simplify its use in generic code and coroutines, `Result` is specialized
/// for `void`.
///
/// ### Checking for success
///
/// `Result<T, StatusType>` can never hold an OK error status; instead, the
/// presence of an object of type `T` indicates success (`status().ok() ==
/// true`). Use the `Result<T, StatusType>::ok()` member function to check
/// for success.
///
/// Example:
///
/// @code{.cpp}
///   Result<Foo> result = DoBigCalculationThatCouldFail();
///   if (result.ok()) {
///     result->DoSomethingCool();
///   } else {
///     PW_LOG_ERROR("Calculation failed: %s", result.status().str());
///   }
/// @endcode
///
/// ### Accessing objects
///
/// Accessing the object held by a `Result<T, StatusType>` should be performed
/// via `operator*` or `operator->`, after a call to `ok()` confirms that the
/// `Result<T, StatusType>` holds an object of type `T`:
///
/// Example:
///
/// @code{.cpp}
///   Result<int> i = GetCount();
///   if (i.ok()) {
///     updated_total += *i;
///   }
/// @endcode
///
/// Using `Result<T, StatusType>::value()` when no valid value is present will
/// trigger a `PW_ASSERT`.
///
/// Example:
///
/// @code{.cpp}
///   Result<Foo> result = DoBigCalculationThatCouldFail();
///   const Foo& foo = result.value();  // Asserts/crashes if no value present
///   foo.DoSomethingCool();
/// @endcode
///
/// ### Constructing result objects
///
/// A `Result<T*>` can be constructed from a null pointer like any other pointer
/// value, and the result will be that `ok()` returns `true` and `value()`
/// returns `nullptr`. Checking the value of a pointer in a `Result<T*>`
/// generally requires a bit more care, to ensure both that a value is present
/// and that value is not null:
///
/// @code{.cpp}
///   Result<Foo*> result = LookUpTheFoo(arg);
///   if (!result.ok()) {
///     PW_LOG_ERROR("Unable to look up the Foo: %s", result.status().str());
///   } else if (*result == nullptr) {
///     PW_LOG_ERROR("Unexpected null pointer");
///   } else {
///     (*result)->DoSomethingCool();
///   }
/// @endcode
///
/// Example factory implementation returning `Result<T>`:
///
/// @code{.cpp}
///   Result<Foo> FooFactory::MakeFoo(int arg) {
///     if (arg <= 0) {
///       return pw::Status::InvalidArgument();
///     }
///     return Foo(arg);
///   }
/// @endcode
///
/// ### `Result<Status>` and `Result<StatusType, StatusType>`
///
/// Prefer returning `StatusType` (or `Result<void, StatusType>` in generic
/// code) instead of `Result<StatusType, StatusType>` when no additional value
/// is needed. However, `Result<StatusType, StatusType>` is supported for
/// generic code that wraps functions returning `StatusType`.
///
/// Because the value type and the status type are the same in
/// `Result<StatusType, StatusType>`, constructing, assigning, or comparing with
/// a `StatusType` (or `StatusType::Code`) always operates on the **contained
/// value** (`ok() == true`), even if the provided status is not OK. To set an
/// error status on a `Result<StatusType, StatusType>`, call `reset()`. To check
/// or compare the status of the `Result` itself, use `ok()` or `status()`.
///
/// @example{pw_result/result_test.cc,pw_result-status-value}
///
/// @tparam T Type of the contained value (or `void`).
/// @tparam StatusType Status type that represents the error. Defaults to
///   `pw::Status`. Must be derived from `pw::StatusBase` and use an enum code.
template <typename T, typename StatusType>
class PW_ATTRIBUTE_PREFERRED_NAME(Optional<T>) [[nodiscard]] PW_ATTRIBUTE_OWNER
Result final : private internal_result::ResultData<T, StatusType> {
  template <typename U, typename>
  friend class Result;

  friend struct internal_result::Monadic;

  template <typename U, typename S>
  friend constexpr U&& internal::ConvertToValue(Result<U, S>& result) noexcept;

  using Base = internal_result::ResultData<T, StatusType>;

 public:
  /// Generic `value_type` member for use within generic programming. This usage
  /// is analogous to that of `std::optional::value_type`.
  using value_type = T;

  /// The status type used to represent the status of this `Result`. Defaults to
  /// `pw::Status`.
  using status_type = StatusType;

  static_assert(!std::is_reference_v<T>,
                "pw::Result does not support reference types");
  static_assert(!std::is_array_v<T>, "pw::Result does not support array types");
  static_assert(std::is_object_v<T>,
                "pw::Result requires an object type (or void)");
  static_assert(!std::is_same_v<std::remove_cv_t<T>, std::in_place_t>,
                "pw::Result cannot wrap std::in_place_t");
  static_assert(!std::is_same_v<std::remove_cv_t<T>, std::nullopt_t>,
                "pw::Result cannot wrap std::nullopt_t");
  static_assert(internal::is_status_v<status_type>,
                "The status type must derive from pw::StatusBase");
  static_assert(std::is_enum_v<typename status_type::Code>,
                "pw::Result only supports status types with enum codes");

  // Constructors

  /// Constructs a new `Result<T>` with a `pw::Status::Unknown()` status.
  ///
  /// This constructor is marked `explicit` to prevent usages in return values
  /// (e.g. `return {}`) under the misconception that `Result<std::vector<int>>`
  /// (for example) will be initialized with an empty vector.
  ///
  /// Only enabled when `StatusType` is `pw::Status`.
  template <typename S = StatusType,
            std::enable_if_t<std::is_same_v<S, Status>, int> = 0>
  explicit constexpr Result() noexcept
      : Base(internal_result::kEmptyTag, Status::Unknown()) {}

  /// Constructs an empty `Optional<T>` with no value (`has_value() == false`).
  template <typename S = StatusType,
            std::enable_if_t<std::is_same_v<S, HasValue>, int> = 0>
  constexpr Result() noexcept
      : Base(internal_result::kEmptyTag, HasValue(HasValue::kEmpty)) {}

  /// Constructs an empty `Optional<T>` from `std::nullopt`
  /// (`has_value() == false`).
  template <typename S = StatusType,
            std::enable_if_t<std::is_same_v<S, HasValue>, int> = 0>
  constexpr Result(std::nullopt_t) noexcept  // NOLINT
      : Base(internal_result::kEmptyTag, HasValue(HasValue::kEmpty)) {}

  /// Resets an `Optional<T>` to an empty state (`has_value() == false`).
  template <typename S = StatusType,
            std::enable_if_t<std::is_same_v<S, HasValue>, int> = 0>
  constexpr Result& operator=(std::nullopt_t) noexcept {
    reset();
    return *this;
  }

  /// `Result<T, StatusType>` is copy constructible if `T` is copy
  /// constructible (and trivially copy constructible if `T` and `StatusType`
  /// are trivially copy constructible).
  constexpr Result(const Result&) = default;
  /// `Result<T, StatusType>` is copy assignable if `T` is copy constructible
  /// and copy assignable (and trivially copy assignable if `T` and `StatusType`
  /// are trivially destructible, copy constructible, and copy assignable).
  constexpr Result& operator=(const Result&) = default;

  /// `Result<T, StatusType>` is move constructible if `T` is move
  /// constructible (and trivially move constructible if `T` and `StatusType`
  /// are trivially move constructible).
  constexpr Result(Result&&) = default;
  /// `Result<T, StatusType>` is move assignable if `T` is move constructible
  /// and move assignable (and trivially move assignable if `T` and `StatusType`
  /// are trivially destructible, move constructible, and move assignable).
  constexpr Result& operator=(Result&&) = default;

  // Converting Constructors

  /// Constructs a new `Result<T, StatusType>` from a `Result<U, StatusType>`
  /// when `T` is constructible from `U`.
  ///
  /// To avoid ambiguity, these constructors are disabled if `T` is also
  /// constructible from `Result<U, StatusType>`. This constructor is explicit
  /// if and only if the corresponding construction of `T` from `U` is
  /// explicit. (This constructor inherits its explicitness from the underlying
  /// constructor.)
  template <typename U,
            std::enable_if_t<
                internal_result::
                    kCanConvertFromResult<T, U, const U&, StatusType, true>,
                int> = 0>
  constexpr Result(const Result<U, StatusType>& other) noexcept  // NOLINT
      : Base(internal_result::kFromResultTag,
             static_cast<
                 const internal_result::ResultStorageBase<U, StatusType>&>(
                 other)) {}

  template <typename U,
            std::enable_if_t<
                internal_result::
                    kCanConvertFromResult<T, U, const U&, StatusType, false>,
                int> = 0>
  explicit constexpr Result(const Result<U, StatusType>& other) noexcept
      : Base(internal_result::kFromResultTag,
             static_cast<
                 const internal_result::ResultStorageBase<U, StatusType>&>(
                 other)) {}

  template <
      typename U,
      std::enable_if_t<
          internal_result::kCanConvertFromResult<T, U, U&&, StatusType, true>,
          int> = 0>
  constexpr Result(Result<U, StatusType>&& other) noexcept  // NOLINT
      : Base(internal_result::kFromResultTag,
             static_cast<internal_result::ResultStorageBase<U, StatusType>&&>(
                 other)) {}

  template <
      typename U,
      std::enable_if_t<
          internal_result::kCanConvertFromResult<T, U, U&&, StatusType, false>,
          int> = 0>
  explicit constexpr Result(Result<U, StatusType>&& other) noexcept
      : Base(internal_result::kFromResultTag,
             static_cast<internal_result::ResultStorageBase<U, StatusType>&&>(
                 other)) {}

  // Converting Assignment Operators

  /// Assigns a `Result<T, StatusType>` from a `Result<U, StatusType>`.
  ///
  /// @pre These overloads only apply if `Result<T, StatusType>` is
  /// constructible and assignable from `Result<U, StatusType>` and `Result<T,
  /// StatusType>` cannot be directly assigned from `Result<U, StatusType>`.
  /// @pre If both `Result<T, StatusType>` and `Result<U, StatusType>` are OK,
  /// assigns `U` to `T` directly.
  /// @pre If `Result<T, StatusType>` is OK and `Result<U, StatusType>` contains
  /// an error code, destroys the value of `Result<T, StatusType>` and assigns
  /// the error status from `Result<U, StatusType>`.
  /// @pre If `Result<T, StatusType>` contains an error code and `Result<U,
  /// StatusType>` is OK, directly initializes `T` from `U`.
  /// @pre If both `Result<T, StatusType>` and `Result<U, StatusType>` contain
  /// an error code, assigns the status in `Result<U, StatusType>` to `Result<T,
  /// StatusType>`.
  template <
      typename U,
      std::enable_if_t<
          internal_result::kCanAssignFromResult<T, U, const U&, StatusType>,
          int> = 0>
  constexpr Result& operator=(const Result<U, StatusType>& other) noexcept {
    this->AssignFrom(
        static_cast<const internal_result::ResultStorageBase<U, StatusType>&>(
            other));
    return *this;
  }

  template <typename U,
            std::enable_if_t<
                internal_result::kCanAssignFromResult<T, U, U&&, StatusType>,
                int> = 0>
  constexpr Result& operator=(Result<U, StatusType>&& other) noexcept {
    this->AssignFrom(
        static_cast<internal_result::ResultStorageBase<U, StatusType>&&>(
            other));
    return *this;
  }

  /// Constructs an `Optional<T>` from a `std::optional<U>` when `T` is
  /// constructible from `U`.
  ///
  /// Disabled unless `StatusType` is `HasValue` and `T` is not constructible or
  /// convertible from `std::optional<U>` directly (except when `T` is `bool`;
  /// see LWG 3836). Explicit if and only if converting `U` to `T` is explicit.
  template <
      typename U,
      std::enable_if_t<
          internal_result::
              kCanConvertFromStdOptional<T, U, const U&, StatusType, true>,
          int> = 0>
  constexpr Result(const std::optional<U>& other) noexcept  // NOLINT
      : Base(internal_result::kFromStdOptionalTag, other) {}

  /// @copydoc Result(const std::optional<U>&)
  template <
      typename U,
      std::enable_if_t<
          internal_result::
              kCanConvertFromStdOptional<T, U, const U&, StatusType, false>,
          int> = 0>
  explicit constexpr Result(const std::optional<U>& other) noexcept
      : Base(internal_result::kFromStdOptionalTag, other) {}

  /// @copydoc Result(const std::optional<U>&)
  template <typename U,
            std::enable_if_t<
                internal_result::
                    kCanConvertFromStdOptional<T, U, U&&, StatusType, true>,
                int> = 0>
  constexpr Result(std::optional<U>&& other) noexcept  // NOLINT
      : Base(internal_result::kFromStdOptionalTag, std::move(other)) {}

  /// @copydoc Result(const std::optional<U>&)
  template <typename U,
            std::enable_if_t<
                internal_result::
                    kCanConvertFromStdOptional<T, U, U&&, StatusType, false>,
                int> = 0>
  explicit constexpr Result(std::optional<U>&& other) noexcept
      : Base(internal_result::kFromStdOptionalTag, std::move(other)) {}

  /// Assigns an `Optional<T>` from a `std::optional<U>`.
  template <typename U,
            std::enable_if_t<
                internal_result::
                    kCanAssignFromStdOptional<T, U, const U&, StatusType>,
                int> = 0>
  constexpr Result& operator=(const std::optional<U>& other) noexcept {
    this->AssignFromStdOptional(other);
    return *this;
  }

  /// @copydoc operator=(const std::optional<U>&)
  template <
      typename U,
      std::enable_if_t<
          internal_result::kCanAssignFromStdOptional<T, U, U&&, StatusType>,
          int> = 0>
  constexpr Result& operator=(std::optional<U>&& other) noexcept {
    this->AssignFromStdOptional(std::move(other));
    return *this;
  }

  /// Constructs a new `Result<T, StatusType>` with a non-OK status.
  ///
  /// After calling this constructor, `this->ok()` will be `false` and calls to
  /// `value()` will trigger a `PW_ASSERT`.
  ///
  /// The constructor takes any type `U` that is constructible/convertible to
  /// `status_type`. This constructor is explicit if and only if `U` is not
  /// implicitly convertible to `status_type`.
  ///
  /// Disabled when `T` is `StatusType` (in which case constructing from a
  /// status initializes the contained value; use `reset()` to set an error
  /// status).
  ///
  /// @pre `!status_type(std::forward<U>(v)).ok()`. This requirement is asserted
  /// via `PW_ASSERT`.
  template <
      typename U = status_type,
      std::enable_if_t<
          internal_result::kCanConstructFromStatus<T, U&&, StatusType, true>,
          int> = 0>
  constexpr Result(U&& v)  // NOLINT
      : Base(static_cast<status_type>(std::forward<U>(v))) {}

  template <
      typename U = status_type,
      std::enable_if_t<
          internal_result::kCanConstructFromStatus<T, U&&, StatusType, false>,
          int> = 0>
  explicit constexpr Result(U&& v)
      : Base(static_cast<status_type>(std::forward<U>(v))) {}

  /// Assigns a non-OK status to this `Result<T, StatusType>`, destroying any
  /// currently held value.
  ///
  /// Disabled when `T` is `StatusType` (in which case assigning a status
  /// updates the contained value; use `reset()` to set an error status).
  ///
  /// @pre `!status_type(std::forward<U>(v)).ok()`. This requirement is asserted
  /// via `PW_ASSERT`.
  template <typename U = status_type,
            std::enable_if_t<
                internal_result::kCanAssignFromStatus<T, U&&, StatusType>,
                int> = 0>
  constexpr Result& operator=(U&& v) {
    this->AssignStatus(static_cast<status_type>(std::forward<U>(v)));
    return *this;
  }

  /// Perfect-forwarding value assignment operator.
  ///
  /// If `*this` contains a `T` value before the call, the contained value is
  /// assigned from `std::forward<U>(v)`. Otherwise, it is directly initialized
  /// from `std::forward<U>(v)`.
  ///
  /// @pre `std::is_constructible_v<T, U>` is true.
  /// @pre `std::is_assignable_v<T&, U>` is true.
  /// @pre `std::is_same_v<Result<T, StatusType>, std::remove_cvref_t<U>>` is
  /// false.
  /// @pre Assigning `U` to `T` is not ambiguous. If `U` is `Result<V,
  /// StatusType>` and `T` is constructible and assignable from both `Result<V,
  /// StatusType>` and `V`, the assignment is considered bug-prone and ambiguous
  /// and thus will fail to compile. For example:
  /// @code{.cpp}
  ///   Result<bool> s1 = true;  // s1.ok() && *s1 == true
  ///   Result<bool> s2 = false;  // s2.ok() && *s2 == false
  ///   s1 = s2;  // ambiguous, `s1 = *s2` or `s1 = bool(s2)`?
  /// @endcode
  template <typename U = std::remove_cv_t<T>,
            typename = std::enable_if_t<
                internal_result::kCanAssignFromValue<T, U&&, StatusType>>>
  constexpr Result& operator=(U&& v) noexcept {
    this->Assign(std::forward<U>(v));
    return *this;
  }

  // Pigweed always builds without exceptions (-fno-exceptions), so `noexcept`
  // qualifiers throughout `Result` are unconditional.

  /// Constructs the inner value `T` in-place using the provided args, using the
  /// `T(args...)` constructor.
  template <typename... Args,
            std::enable_if_t<std::is_constructible_v<T, Args...>, int> = 0>
  explicit constexpr Result(std::in_place_t, Args&&... args) noexcept
      : Base(std::in_place, std::forward<Args>(args)...) {}

  template <typename U,
            typename... Args,
            std::enable_if_t<
                std::is_constructible_v<T, std::initializer_list<U>&, Args...>,
                int> = 0>
  explicit constexpr Result(std::in_place_t,
                            std::initializer_list<U> ilist,
                            Args&&... args) noexcept
      : Base(std::in_place, ilist, std::forward<Args>(args)...) {}

  /// Constructs the inner value `T` in-place using the provided arg, using the
  /// `T(U)` (direct-initialization) constructor.
  ///
  /// @pre This constructor is only valid if `T` can be constructed from a `U`.
  /// Can accept move or copy constructors.
  ///
  /// This constructor is explicit if `U` is not convertible to `T`. To avoid
  /// ambiguity, this constructor is disabled if `U` is a `Result<J,
  /// StatusType>`, where `J` is convertible to `T`.
  template <
      typename U = std::remove_cv_t<T>,
      std::enable_if_t<
          internal_result::kCanConstructFromValue<T, U&&, StatusType, true>,
          int> = 0>
  constexpr Result(U&& u) noexcept  // NOLINT
      : Base(std::in_place, std::forward<U>(u)) {}

  template <
      typename U = std::remove_cv_t<T>,
      std::enable_if_t<
          internal_result::kCanConstructFromValue<T, U&&, StatusType, false>,
          int> = 0>
  explicit constexpr Result(U&& u) noexcept
      : Base(std::in_place, std::forward<U>(u)) {}

  /// @returns Whether or not this `Result<T, StatusType>` holds a `T` value.
  /// This member function is analogous to `Status::ok()` and should be used
  /// similarly to check the status of return values.
  ///
  /// Example:
  ///
  /// @code{.cpp}
  ///   Result<Foo> result = DoBigCalculationThatCouldFail();
  ///   if (result.ok()) {
  ///     // Handle result
  ///   } else {
  ///     // Handle error
  ///   }
  /// @endcode
  [[nodiscard]] constexpr bool ok() const noexcept { return Base::status.ok(); }

  /// @returns `true` if this `Result<T, StatusType>` holds a `T` value
  /// (`ok() == true`). Provided for compatibility with `std::optional`.
  [[nodiscard]] constexpr bool has_value() const noexcept { return ok(); }

  /// Explicit boolean conversion operator for `Optional<T>`. Returns `true` if
  /// a value is present (`has_value() == true`).
  template <typename S = StatusType,
            std::enable_if_t<std::is_same_v<S, HasValue>, int> = 0>
  explicit constexpr operator bool() const noexcept {
    return ok();
  }

  /// Converts an `Optional<T>` (`Result<T, HasValue>`) to a
  /// `std::optional<std::remove_cv_t<T>>`.
  ///
  /// This is a named method rather than a conversion operator because
  /// `std::optional`'s forwarding constructor `optional(U&&)` is an exact match
  /// in direct-initialization (e.g. `std::optional<bool> s(opt)`) and would
  /// construct the `bool` from `explicit operator bool()`, yielding
  /// `has_value()` instead of the held value.
  template <typename S = StatusType,
            typename U = std::remove_cv_t<T>,
            std::enable_if_t<std::is_same_v<S, HasValue> &&
                                 std::is_constructible_v<U, const T&>,
                             int> = 0>
  [[nodiscard]] constexpr std::optional<U> std_optional() const& noexcept {
    if (ok()) {
      return std::optional<U>(std::in_place, this->data());
    }
    return std::nullopt;
  }

  /// @copydoc std_optional
  template <typename S = StatusType,
            typename U = std::remove_cv_t<T>,
            std::enable_if_t<std::is_same_v<S, HasValue> &&
                                 std::is_constructible_v<U, T&&>,
                             int> = 0>
  [[nodiscard]] constexpr std::optional<U> std_optional() && noexcept {
    if (ok()) {
      return std::optional<U>(std::in_place, std::move(this->data()));
    }
    return std::nullopt;
  }

  /// @returns The current `status_type` contained within the
  /// `Result<T, StatusType>`. If `Result<T, StatusType>` contains a `T`, then
  /// this function returns an OK status (`ok() == true`).
  [[nodiscard]] constexpr status_type status() const noexcept {
    return Base::status;
  }

  /// Destroys the contained value, if any, and resets an `Optional<T>` to an
  /// empty state (`has_value() == false`).
  template <typename S = StatusType,
            std::enable_if_t<std::is_same_v<S, HasValue>, int> = 0>
  constexpr void reset() noexcept {
    reset<HasValue::kEmpty>();
  }

  /// Destroys the contained value, if any, and sets the status. The status must
  /// not be OK. To avoid a runtime check, use the `reset<kCode>()`
  /// function template whenever possible.
  template <typename S = StatusType,
            std::enable_if_t<!std::is_same_v<S, HasValue>, int> = 0>
  constexpr void reset(status_type error_status) {
    this->AssignStatus(std::move(error_status));
  }

  /// @copydoc reset
  template <typename C,
            typename S = StatusType,
            std::enable_if_t<!std::is_same_v<S, HasValue> &&
                                 std::is_same_v<C, typename S::Code>,
                             int> = 0>
  constexpr void reset(C code) {
    this->AssignStatus(status_type(code));
  }

  /// @copydoc reset
  template <typename status_type::Code kCode>
  constexpr void reset() noexcept {
    this->template AssignStatus<kCode>();
  }

  /// @returns A reference to the held value if `this->ok()`. Otherwise,
  /// terminates the process via `PW_ASSERT`.
  ///
  /// If you have already checked the status using `this->ok()`, you probably
  /// want to use `operator*()` or `operator->()` to access the value instead of
  /// `value`.
  ///
  /// For value types that are cheap to copy, prefer simple code:
  ///
  /// @code{.cpp}
  ///   T value = result.value();
  /// @endcode
  ///
  /// Otherwise, if the value type is expensive to copy, but can be left
  /// in the `Result<T, StatusType>`, simply assign to a reference:
  ///
  /// @code{.cpp}
  ///   T& value = result.value();  // or `const T&`
  /// @endcode
  ///
  /// Otherwise, if the value type supports an efficient move, it can be
  /// used as follows:
  ///
  /// @code{.cpp}
  ///   T value = std::move(result).value();
  /// @endcode
  ///
  /// The `std::move` on `result` instead of on the whole expression enables
  /// warnings about possible uses of the result object after the move.
  PW_ALWAYS_INLINE constexpr const T& value()
      const& PW_ATTRIBUTE_LIFETIME_BOUND {
    internal_result::AssertValuePresent(ok());
    return this->data();
  }
  /// @copydoc value
  PW_ALWAYS_INLINE constexpr T& value() & PW_ATTRIBUTE_LIFETIME_BOUND {
    internal_result::AssertValuePresent(ok());
    return this->data();
  }
  /// @copydoc value
  PW_ALWAYS_INLINE constexpr const T&& value()
      const&& PW_ATTRIBUTE_LIFETIME_BOUND {
    internal_result::AssertValuePresent(ok());
    return std::move(this->data());
  }
  /// @copydoc value
  PW_ALWAYS_INLINE constexpr T&& value() && PW_ATTRIBUTE_LIFETIME_BOUND {
    internal_result::AssertValuePresent(ok());
    return std::move(this->data());
  }

  /// @returns A reference to the current value. Only checks if a value is
  /// present if `PW_ASSERT_ENABLE_DEBUG` is enabled (via `PW_DASSERT`).
  ///
  /// @pre `this->ok() == true`, otherwise the behavior is undefined.
  ///
  /// Use `this->ok()` to verify that there is a current value within the
  /// `Result<T, StatusType>`. Alternatively, see the `value()` member function
  /// for a similar API that guarantees crashing if there is no current value.
  PW_ALWAYS_INLINE constexpr const T& operator*() const& noexcept
      PW_ATTRIBUTE_LIFETIME_BOUND {
    internal_result::DAssertValuePresent(ok());
    return this->data();
  }
  /// @copydoc operator*
  PW_ALWAYS_INLINE constexpr T& operator*() & noexcept
      PW_ATTRIBUTE_LIFETIME_BOUND {
    internal_result::DAssertValuePresent(ok());
    return this->data();
  }
  /// @copydoc operator*
  PW_ALWAYS_INLINE constexpr const T&& operator*() const&& noexcept
      PW_ATTRIBUTE_LIFETIME_BOUND {
    internal_result::DAssertValuePresent(ok());
    return std::move(this->data());
  }
  /// @copydoc operator*
  PW_ALWAYS_INLINE constexpr T&& operator*() && noexcept
      PW_ATTRIBUTE_LIFETIME_BOUND {
    internal_result::DAssertValuePresent(ok());
    return std::move(this->data());
  }

  /// @returns A pointer to the current value. Only checks if a value is
  /// present if `PW_ASSERT_ENABLE_DEBUG` is enabled (via `PW_DASSERT`).
  ///
  /// @pre `this->ok() == true`, otherwise the behavior is undefined.
  ///
  /// Use `this->ok()` to verify that there is a current value.
  PW_ALWAYS_INLINE constexpr const T* operator->() const noexcept
      PW_ATTRIBUTE_LIFETIME_BOUND {
    internal_result::DAssertValuePresent(ok());
    return std::addressof(this->data());
  }
  /// @copydoc operator->
  PW_ALWAYS_INLINE constexpr T* operator->() noexcept
      PW_ATTRIBUTE_LIFETIME_BOUND {
    internal_result::DAssertValuePresent(ok());
    return std::addressof(this->data());
  }

  /// @returns The current value if `this->ok() == true`. Otherwise constructs a
  /// value using the provided `default_value`.
  ///
  /// Unlike `value`, this function returns by value, copying the current value
  /// if necessary. If the value type supports an efficient move, it can be used
  /// as follows:
  ///
  /// @code{.cpp}
  ///   T value = std::move(result).value_or(def);
  /// @endcode
  ///
  /// Unlike with `value`, calling `std::move()` on the result of `value_or`
  /// will still trigger a copy.
  template <typename U = std::remove_cv_t<T>>
  constexpr std::remove_cv_t<T> value_or(U&& default_value) const& noexcept {
    static_assert(std::is_constructible_v<std::remove_cv_t<T>, const T&>,
                  "Result::value_or() const& requires T to be copy "
                  "constructible");
    static_assert(std::is_convertible_v<U&&, std::remove_cv_t<T>>,
                  "U&& must be convertible to T");
    if (ok()) {
      return this->data();
    }
    return static_cast<std::remove_cv_t<T>>(std::forward<U>(default_value));
  }
  /// @copydoc value_or
  template <typename U = std::remove_cv_t<T>>
  constexpr std::remove_cv_t<T> value_or(U&& default_value) && noexcept {
    static_assert(std::is_constructible_v<std::remove_cv_t<T>, T&&>,
                  "Result::value_or() && requires T to be move constructible");
    static_assert(std::is_convertible_v<U&&, std::remove_cv_t<T>>,
                  "U&& must be convertible to T");
    if (ok()) {
      return std::move(this->data());
    }
    return static_cast<std::remove_cv_t<T>>(std::forward<U>(default_value));
  }

  /// Ignores any errors. This method does nothing except potentially suppress
  /// complaints from any tools that are checking that errors are not dropped.
  constexpr void IgnoreError() const noexcept {}

  /// Reconstructs the inner value `T` in-place using the provided args, using
  /// the `T(args...)` constructor.
  ///
  /// @returns A reference to the reconstructed `T`.
  template <typename... Args,
            std::enable_if_t<std::is_constructible_v<T, Args...>, int> = 0>
  constexpr T& emplace(Args&&... args) noexcept PW_ATTRIBUTE_LIFETIME_BOUND {
    this->Destroy();
    this->MakeValue(std::forward<Args>(args)...);
    Base::status = status_type();
    return this->data();
  }

  /// @copydoc emplace
  template <typename U,
            typename... Args,
            std::enable_if_t<
                std::is_constructible_v<T, std::initializer_list<U>&, Args...>,
                int> = 0>
  constexpr T& emplace(std::initializer_list<U> ilist, Args&&... args) noexcept
      PW_ATTRIBUTE_LIFETIME_BOUND {
    this->Destroy();
    this->MakeValue(ilist, std::forward<Args>(args)...);
    Base::status = status_type();
    return this->data();
  }

  /// Swaps the contents of `*this` and `other`.
  PW_CONSTEXPR_CPP20 void swap(Result& other) noexcept {
    static_assert(std::is_move_constructible_v<T>,
                  "Result::swap requires T to be move constructible");
    static_assert(std::is_swappable_v<T>,
                  "Result::swap requires T to be swappable");
    static_assert(std::is_move_constructible_v<status_type>,
                  "Result::swap requires StatusType to be move constructible");
    static_assert(std::is_swappable_v<status_type>,
                  "Result::swap requires StatusType to be swappable");
    using std::swap;
    if (ok() && other.ok()) {
      swap(this->data(), other.data());
      swap(Base::status, other.Base::status);
    } else if (ok() && !other.ok()) {
      other.MakeValue(std::move(this->data()));
      this->Destroy();
      swap(Base::status, other.Base::status);
    } else if (!ok() && other.ok()) {
      other.swap(*this);
    } else {
      swap(Base::status, other.Base::status);
    }
  }

  /// Swaps two `Result<T, StatusType>` objects via ADL. Only participates in
  /// overload resolution if `T` is move-constructible and swappable.
  template <typename U = T,
            std::enable_if_t<std::is_move_constructible_v<U> &&
                                 std::is_swappable_v<U> &&
                                 std::is_move_constructible_v<status_type> &&
                                 std::is_swappable_v<status_type>,
                             int> = 0>
  friend PW_CONSTEXPR_CPP20 void swap(Result& lhs, Result& rhs) noexcept {
    lhs.swap(rhs);
  }

  // Monadic operations

  /// @returns The `Result` from invoking `function` on the held value if
  /// `ok()`. Otherwise, returns a `Result` with the contained error status.
  template <typename Fn,
            std::enable_if_t<std::is_invocable_v<Fn, T&>, int> = 0,
            typename Ret = internal_result::InvokeResultType<Fn, T&>>
  constexpr Ret and_then(Fn&& function) & {
    return internal_result::Monadic::AndThen<Ret, status_type>(
        ok(), Base::status, std::forward<Fn>(function), this->data());
  }

  /// @copydoc and_then
  template <typename Fn,
            std::enable_if_t<std::is_invocable_v<Fn, T&&>, int> = 0,
            typename Ret = internal_result::InvokeResultType<Fn, T&&>>
  constexpr Ret and_then(Fn&& function) && {
    return internal_result::Monadic::AndThen<Ret, status_type>(
        ok(),
        std::move(Base::status),
        std::forward<Fn>(function),
        std::move(this->data()));
  }

  /// @copydoc and_then
  template <typename Fn,
            std::enable_if_t<std::is_invocable_v<Fn, const T&>, int> = 0,
            typename Ret = internal_result::InvokeResultType<Fn, const T&>>
  constexpr Ret and_then(Fn&& function) const& {
    return internal_result::Monadic::AndThen<Ret, status_type>(
        ok(), Base::status, std::forward<Fn>(function), this->data());
  }

  /// @copydoc and_then
  template <typename Fn,
            std::enable_if_t<std::is_invocable_v<Fn, const T&&>, int> = 0,
            typename Ret = internal_result::InvokeResultType<Fn, const T&&>>
  constexpr Ret and_then(Fn&& function) const&& {
    return internal_result::Monadic::AndThen<Ret, status_type>(
        ok(),
        std::move(Base::status),
        std::forward<Fn>(function),
        std::move(this->data()));
  }

  /// @returns This `Result<T, StatusType>` if it has a value, otherwise invokes
  /// the given `function` with `status()` (if invocable with `status_type`) or
  /// with zero arguments. The function must return a type convertible to
  /// `Result<T, StatusType>` or `void`.
  template <
      typename Fn,
      typename U = T,
      typename S = status_type,
      std::enable_if_t<
          std::is_copy_constructible_v<U> && std::is_copy_constructible_v<S> &&
              internal_result::kIsOrElseInvocable<Fn, const status_type&>,
          int> = 0>
  constexpr Result<T, StatusType> or_else(Fn&& function) const& {
    return internal_result::OrElse<Result<T, StatusType>>(
        *this, std::forward<Fn>(function), Base::status);
  }

  /// @copydoc or_else
  template <
      typename Fn,
      typename U = T,
      typename S = status_type,
      std::enable_if_t<
          std::is_move_constructible_v<U> && std::is_move_constructible_v<S> &&
              internal_result::kIsOrElseInvocable<Fn, status_type&&>,
          int> = 0>
  constexpr Result<T, StatusType> or_else(Fn&& function) && {
    return internal_result::OrElse<Result<T, StatusType>>(
        std::move(*this), std::forward<Fn>(function), std::move(Base::status));
  }

  /// @returns A `Result<U, StatusType>` containing the result of invoking
  /// `function` on the held value if `*this` contains a value. Otherwise,
  /// returns a `Result<U, StatusType>` with the same status as `*this`.
  ///
  /// For `Optional<T>` (`StatusType` is `HasValue`), `function` must return a
  /// non-reference, non-`void`, non-array object type other than
  /// `std::in_place_t` or `std::nullopt_t` (matching
  /// `std::optional::transform`).
  template <
      typename Fn,
      std::enable_if_t<std::is_invocable_v<Fn, T&>, int> = 0,
      typename Ret = internal_result::TransformResultType<StatusType, Fn, T&>>
  constexpr Result<Ret, StatusType> transform(Fn&& function) & {
    return internal_result::Monadic::Transform<Ret, status_type>(
        ok(), Base::status, std::forward<Fn>(function), this->data());
  }

  /// @copydoc transform
  template <
      typename Fn,
      std::enable_if_t<std::is_invocable_v<Fn, T&&>, int> = 0,
      typename Ret = internal_result::TransformResultType<StatusType, Fn, T&&>>
  constexpr Result<Ret, StatusType> transform(Fn&& function) && {
    return internal_result::Monadic::Transform<Ret, status_type>(
        ok(),
        std::move(Base::status),
        std::forward<Fn>(function),
        std::move(this->data()));
  }

  /// @copydoc transform
  template <typename Fn,
            std::enable_if_t<std::is_invocable_v<Fn, const T&>, int> = 0,
            typename Ret =
                internal_result::TransformResultType<StatusType, Fn, const T&>>
  constexpr Result<Ret, StatusType> transform(Fn&& function) const& {
    return internal_result::Monadic::Transform<Ret, status_type>(
        ok(), Base::status, std::forward<Fn>(function), this->data());
  }

  /// @copydoc transform
  template <typename Fn,
            std::enable_if_t<std::is_invocable_v<Fn, const T&&>, int> = 0,
            typename Ret =
                internal_result::TransformResultType<StatusType, Fn, const T&&>>
  constexpr Result<Ret, StatusType> transform(Fn&& function) const&& {
    return internal_result::Monadic::Transform<Ret, status_type>(
        ok(),
        std::move(Base::status),
        std::forward<Fn>(function),
        std::move(this->data()));
  }

  /// Compares the status of a `Result<T, StatusType>` with a status. A `Result`
  /// holding a value compares equal to an OK status.
  ///
  /// Disabled when `T` is `StatusType` (in which case `operator==` compares
  /// against the held `StatusType` value).
  template <
      typename U = T,
      std::enable_if_t<internal_result::kEnableStatusComparison<U, status_type>,
                       int> = 0>
  friend constexpr bool operator==(const Result& lhs,
                                   status_type rhs) noexcept {
    return lhs.status() == rhs;
  }
  /// @copydoc operator==(const Result&, status_type)
  template <
      typename U = T,
      std::enable_if_t<internal_result::kEnableStatusComparison<U, status_type>,
                       int> = 0>
  friend constexpr bool operator==(status_type lhs,
                                   const Result& rhs) noexcept {
    return lhs == rhs.status();
  }
  /// @copydoc operator==(const Result&, status_type)
  template <
      typename U = T,
      std::enable_if_t<internal_result::kEnableStatusComparison<U, status_type>,
                       int> = 0>
  friend constexpr bool operator!=(const Result& lhs,
                                   status_type rhs) noexcept {
    return lhs.status() != rhs;
  }
  /// @copydoc operator==(const Result&, status_type)
  template <
      typename U = T,
      std::enable_if_t<internal_result::kEnableStatusComparison<U, status_type>,
                       int> = 0>
  friend constexpr bool operator!=(status_type lhs,
                                   const Result& rhs) noexcept {
    return lhs != rhs.status();
  }

  /// Compares the status of a `Result<T, StatusType>` with a status code.
  ///
  /// Disabled when `T` is `StatusType` or `StatusType::Code` (in which case
  /// `operator==` compares against the held value).
  template <typename U = T,
            std::enable_if_t<
                internal_result::kEnableStatusCodeComparison<U, status_type>,
                int> = 0>
  friend constexpr bool operator==(const Result& lhs,
                                   typename status_type::Code rhs) noexcept {
    return lhs.status() == rhs;
  }
  /// @copydoc operator==(const Result&, typename status_type::Code)
  template <typename U = T,
            std::enable_if_t<
                internal_result::kEnableStatusCodeComparison<U, status_type>,
                int> = 0>
  friend constexpr bool operator==(typename status_type::Code lhs,
                                   const Result& rhs) noexcept {
    return lhs == rhs.status();
  }
  /// @copydoc operator==(const Result&, typename status_type::Code)
  template <typename U = T,
            std::enable_if_t<
                internal_result::kEnableStatusCodeComparison<U, status_type>,
                int> = 0>
  friend constexpr bool operator!=(const Result& lhs,
                                   typename status_type::Code rhs) noexcept {
    return lhs.status() != rhs;
  }
  /// @copydoc operator==(const Result&, typename status_type::Code)
  template <typename U = T,
            std::enable_if_t<
                internal_result::kEnableStatusCodeComparison<U, status_type>,
                int> = 0>
  friend constexpr bool operator!=(typename status_type::Code lhs,
                                   const Result& rhs) noexcept {
    return lhs != rhs.status();
  }

 private:
  explicit constexpr Result(internal_result::ErrorTag,
                            status_type error_status) noexcept
      : Base(internal_result::kEmptyTag, std::move(error_status)) {}

  template <typename Fn, typename... Args>
  explicit constexpr Result(internal_result::InvokeTag,
                            Fn&& function,
                            Args&&... args) noexcept
      : Base(internal_result::kInvokeTag,
             std::forward<Fn>(function),
             std::forward<Args>(args)...) {}
};

/// The `void` specialization of `Result` is provided to simplify generic and
/// template code. `Result<void, StatusType>` wraps `StatusType` with the
/// `Result` interface (`ok()`, `has_value()`, `status()`, `value()`,
/// `emplace()`, `reset()`, `swap()`, equality comparisons, and monadic
/// operations).
///
/// Unlike `Result<StatusType, StatusType>` (which contains a `StatusType` value
/// AND a separate `StatusType` error status), `Result<void, StatusType>` holds
/// only a single `StatusType`: constructing or assigning from an OK
/// `StatusType` (or `std::in_place`) sets `ok() == true`, while constructing or
/// assigning from a non-OK `StatusType` (or calling `reset()`) sets
/// `ok() == false`.
///
/// @example{pw_result/result_test.cc,pw_result-void}
///
/// @tparam StatusType Status type that represents the error. Defaults to
///   `pw::Status`.
template <typename StatusType>
class [[nodiscard]] PW_ATTRIBUTE_OWNER Result<void, StatusType> final {
  template <typename U, typename>
  friend class Result;

  friend struct internal_result::Monadic;

 public:
  /// Generic `value_type` member (`void`).
  using value_type = void;

  /// The status type used to represent the status of this `Result`. Defaults to
  /// `pw::Status`.
  using status_type = StatusType;

  static_assert(internal::is_status_v<status_type>,
                "The status type must derive from pw::StatusBase");
  static_assert(std::is_enum_v<typename status_type::Code>,
                "pw::Result only supports status types with enum codes");
  static_assert(!std::is_same_v<StatusType, HasValue>,
                "pw::Optional<void> is not supported");

  /// Constructs a new `Result<void>` with a `pw::Status::Unknown()` status.
  ///
  /// Only enabled when `StatusType` is `pw::Status`.
  template <typename S = StatusType,
            typename = std::enable_if_t<std::is_same_v<S, Status>>>
  explicit constexpr Result() noexcept : status_(Status::Unknown()) {}

  /// Copy constructor.
  constexpr Result(const Result&) = default;
  /// Move constructor.
  constexpr Result(Result&&) = default;
  /// Copy assignment operator.
  constexpr Result& operator=(const Result&) = default;
  /// Move assignment operator.
  constexpr Result& operator=(Result&&) = default;

  /// Constructs a `Result<void, StatusType>` from a status value (either OK or
  /// non-OK).
  constexpr Result(status_type status) noexcept  // NOLINT
      : status_(std::move(status)) {}

  /// Constructs a `Result<void, StatusType>` from any `U` constructible to
  /// `status_type`. This constructor is explicit if and only if `U` is not
  /// implicitly convertible to `status_type`.
  template <
      typename U = status_type,
      std::enable_if_t<
          internal_result::kCanVoidConstructFromStatus<U&&, StatusType, true>,
          int> = 0>
  constexpr Result(U&& v) noexcept  // NOLINT
      : status_(static_cast<status_type>(std::forward<U>(v))) {}

  template <
      typename U = status_type,
      std::enable_if_t<
          internal_result::kCanVoidConstructFromStatus<U&&, StatusType, false>,
          int> = 0>
  explicit constexpr Result(U&& v) noexcept
      : status_(static_cast<status_type>(std::forward<U>(v))) {}

  /// Assigns a status value to this `Result<void, StatusType>`.
  template <typename U = status_type,
            std::enable_if_t<
                internal_result::kCanVoidAssignFromStatus<U&&, StatusType>,
                int> = 0>
  constexpr Result& operator=(U&& v) noexcept {
    status_ = static_cast<status_type>(std::forward<U>(v));
    return *this;
  }

  /// Constructs a `Result<void, StatusType>` indicating success (`ok() ==
  /// true`).
  explicit constexpr Result(std::in_place_t) noexcept : status_() {}

  /// Sets the status to indicate success (`ok() == true`).
  constexpr void emplace() noexcept { status_ = status_type(); }

  /// Sets the status of the `Result` to an error status.
  ///
  /// The status must not be OK (`!status.ok()`). To avoid a runtime check, use
  /// the `reset<kCode>()` function template whenever possible.
  constexpr void reset(status_type status) {
    internal_result::AssertErrorStatus(status.ok());
    status_ = std::move(status);
  }

  /// @copydoc reset
  template <
      typename C,
      std::enable_if_t<std::is_same_v<C, typename status_type::Code>, int> = 0>
  constexpr void reset(C code) {
    reset(status_type(code));
  }

  /// @copydoc reset
  template <typename status_type::Code kCode>
  constexpr void reset() noexcept {
    static_assert(!status_type(kCode).ok(),
                  "Cannot set status to an OK status; use emplace() instead");
    status_ = status_type(kCode);
  }

  /// @returns `true` if the `Result` represents success (`ok() == true`).
  [[nodiscard]] constexpr bool ok() const noexcept { return status_.ok(); }

  /// @returns `true` if the `Result` represents success (`ok() == true`).
  /// Provided for compatibility with `std::optional`.
  [[nodiscard]] constexpr bool has_value() const noexcept { return ok(); }

  /// Asserts that `ok()` is `true` via `PW_ASSERT`.
  constexpr void value() const { internal_result::AssertValuePresent(ok()); }

  /// @returns The current `status_type`.
  [[nodiscard]] constexpr status_type status() const noexcept {
    return status_;
  }

  /// Ignores any errors. This method does nothing except potentially suppress
  /// complaints from any tools that are checking that errors are not dropped.
  constexpr void IgnoreError() const noexcept {}

  /// Swaps the contents of `*this` and `other`.
  PW_CONSTEXPR_CPP20 void swap(Result& other) noexcept {
    static_assert(std::is_move_constructible_v<status_type>,
                  "Result::swap requires StatusType to be move constructible");
    static_assert(std::is_swappable_v<status_type>,
                  "Result::swap requires StatusType to be swappable");
    using std::swap;
    swap(status_, other.status_);
  }

  /// Swaps two `Result<void, StatusType>` objects via ADL.
  template <typename S = status_type,
            std::enable_if_t<std::is_move_constructible_v<S> &&
                                 std::is_swappable_v<S>,
                             int> = 0>
  friend PW_CONSTEXPR_CPP20 void swap(Result& lhs, Result& rhs) noexcept {
    lhs.swap(rhs);
  }

  // Monadic operations

  /// @returns The `Result` from invoking `function()` if `ok()`. Otherwise,
  /// returns a `Result` with the contained error status.
  template <typename Fn,
            std::enable_if_t<std::is_invocable_v<Fn>, int> = 0,
            typename Ret = internal_result::InvokeResultType<Fn>>
  constexpr Ret and_then(Fn&& function) const& {
    return internal_result::Monadic::AndThen<Ret, status_type>(
        ok(), status_, std::forward<Fn>(function));
  }

  /// @copydoc and_then
  template <typename Fn,
            std::enable_if_t<std::is_invocable_v<Fn>, int> = 0,
            typename Ret = internal_result::InvokeResultType<Fn>>
  constexpr Ret and_then(Fn&& function) && {
    return internal_result::Monadic::AndThen<Ret, status_type>(
        ok(), std::move(status_), std::forward<Fn>(function));
  }

  /// @returns This `Result<void, StatusType>` if `ok()`, otherwise invokes
  /// `function` with `status()` (if invocable with `status_type`) or with zero
  /// arguments. The function must return a type convertible to
  /// `Result<void, StatusType>` or `void`.
  template <typename Fn,
            typename S = status_type,
            std::enable_if_t<
                std::is_copy_constructible_v<S> &&
                    internal_result::kIsOrElseInvocable<Fn, const status_type&>,
                int> = 0>
  constexpr Result<void, StatusType> or_else(Fn&& function) const& {
    return internal_result::OrElse<Result<void, StatusType>>(
        *this, std::forward<Fn>(function), status_);
  }

  /// @copydoc or_else
  template <typename Fn,
            typename S = status_type,
            std::enable_if_t<
                std::is_move_constructible_v<S> &&
                    internal_result::kIsOrElseInvocable<Fn, status_type&&>,
                int> = 0>
  constexpr Result<void, StatusType> or_else(Fn&& function) && {
    return internal_result::OrElse<Result<void, StatusType>>(
        std::move(*this), std::forward<Fn>(function), std::move(status_));
  }

  /// @returns A `Result<U, StatusType>` containing the result of invoking
  /// `function()` if `ok()`. Otherwise, returns a `Result<U, StatusType>` with
  /// the same error status as `*this`.
  template <typename Fn,
            std::enable_if_t<std::is_invocable_v<Fn>, int> = 0,
            typename Ret = internal_result::InvokeResultType<Fn>>
  constexpr Result<Ret, StatusType> transform(Fn&& function) const& {
    return internal_result::Monadic::Transform<Ret, status_type>(
        ok(), status_, std::forward<Fn>(function));
  }

  /// @copydoc transform
  template <typename Fn,
            std::enable_if_t<std::is_invocable_v<Fn>, int> = 0,
            typename Ret = internal_result::InvokeResultType<Fn>>
  constexpr Result<Ret, StatusType> transform(Fn&& function) && {
    return internal_result::Monadic::Transform<Ret, status_type>(
        ok(), std::move(status_), std::forward<Fn>(function));
  }

  /// Checks the equality of two `Result<void, StatusType>` objects.
  friend constexpr bool operator==(const Result& lhs,
                                   const Result& rhs) noexcept {
    return lhs.status() == rhs.status();
  }
  /// Checks the inequality of two `Result<void, StatusType>` objects.
  friend constexpr bool operator!=(const Result& lhs,
                                   const Result& rhs) noexcept {
    return lhs.status() != rhs.status();
  }

  /// Compares the status of a `Result<void, StatusType>` with a status.
  friend constexpr bool operator==(const Result& lhs,
                                   status_type rhs) noexcept {
    return lhs.status() == rhs;
  }
  /// @copydoc operator==(const Result&, status_type)
  friend constexpr bool operator==(status_type lhs,
                                   const Result& rhs) noexcept {
    return lhs == rhs.status();
  }
  /// @copydoc operator==(const Result&, status_type)
  friend constexpr bool operator!=(const Result& lhs,
                                   status_type rhs) noexcept {
    return lhs.status() != rhs;
  }
  /// @copydoc operator==(const Result&, status_type)
  friend constexpr bool operator!=(status_type lhs,
                                   const Result& rhs) noexcept {
    return lhs != rhs.status();
  }

  /// Compares the status of a `Result<void, StatusType>` with a status code.
  friend constexpr bool operator==(const Result& lhs,
                                   typename status_type::Code rhs) noexcept {
    return lhs.status() == rhs;
  }
  /// @copydoc operator==(const Result&, typename status_type::Code)
  friend constexpr bool operator==(typename status_type::Code lhs,
                                   const Result& rhs) noexcept {
    return lhs == rhs.status();
  }
  /// @copydoc operator==(const Result&, typename status_type::Code)
  friend constexpr bool operator!=(const Result& lhs,
                                   typename status_type::Code rhs) noexcept {
    return lhs.status() != rhs;
  }
  /// @copydoc operator==(const Result&, typename status_type::Code)
  friend constexpr bool operator!=(typename status_type::Code lhs,
                                   const Result& rhs) noexcept {
    return lhs != rhs.status();
  }

 private:
  explicit constexpr Result(internal_result::ErrorTag,
                            status_type status) noexcept
      : status_(std::move(status)) {}

  status_type status_;
};

/// Creates a `pw::Optional` containing a value initialized from `value`.
template <typename T>
[[nodiscard]] constexpr std::enable_if_t<
    std::is_constructible_v<std::decay_t<T>, T>,
    Optional<std::decay_t<T>>>
make_optional(T&& value) noexcept {
  return Optional<std::decay_t<T>>(std::in_place, std::forward<T>(value));
}

/// Creates a `pw::Optional<T>` constructed in-place from `args...`.
template <typename T, typename... Args>
[[nodiscard]] constexpr std::enable_if_t<std::is_constructible_v<T, Args...>,
                                         Optional<T>>
make_optional(Args&&... args) noexcept {
  return Optional<T>(std::in_place, std::forward<Args>(args)...);
}

/// Creates a `pw::Optional<T>` constructed in-place from `ilist` and `args...`.
template <typename T, typename U, typename... Args>
[[nodiscard]] constexpr std::enable_if_t<
    std::is_constructible_v<T, std::initializer_list<U>&, Args...>,
    Optional<T>>
make_optional(std::initializer_list<U> ilist, Args&&... args) noexcept {
  return Optional<T>(std::in_place, ilist, std::forward<Args>(args)...);
}

/// Deduction guide to allow `Result(v)` and `Optional(v)` (in C++20+) rather
/// than `Result<T>(v)` or `Optional<T>(v)`.
template <typename T, typename StatusType = Status>
Result(T value) -> Result<T, StatusType>;

/// Checks the equality of two `Result` objects with potentially different value
/// types `T` and `U` that share the same `StatusType`. Only enabled if `T` and
/// `U` are equality comparable.
template <typename T,
          typename U,
          typename StatusType,
          std::enable_if_t<internal_result::IsEqualityComparable<T, U>::value,
                           int> = 0>
constexpr bool operator==(const Result<T, StatusType>& lhs,
                          const Result<U, StatusType>& rhs) noexcept {
  if (lhs.ok() && rhs.ok()) {
    return static_cast<bool>(*lhs == *rhs);
  }
  return lhs.status() == rhs.status();
}

/// Checks the inequality of two `Result` objects with potentially different
/// value types `T` and `U` that share the same `StatusType`. Only enabled if
/// `T` and `U` are inequality or equality comparable.
template <typename T,
          typename U,
          typename StatusType,
          std::enable_if_t<internal_result::IsNotEqualComparable<T, U>::value,
                           int> = 0>
constexpr bool operator!=(const Result<T, StatusType>& lhs,
                          const Result<U, StatusType>& rhs) noexcept {
  if constexpr (internal_result::IsInequalityComparable<T, U>::value) {
    if (lhs.ok() && rhs.ok()) {
      return static_cast<bool>(*lhs != *rhs);
    }
    return lhs.status() != rhs.status();
  } else {
    return !(lhs == rhs);
  }
}

/// Relational comparisons between two `Optional` (`Result<T, HasValue>`)
/// objects with potentially different value types `T` and `U`. An empty
/// `Optional` compares less than an engaged `Optional`, and two empty
/// `Optional` objects compare equal.
template <typename T,
          typename U,
          std::enable_if_t<internal_result::IsLessThanComparable<T, U>::value,
                           int> = 0>
constexpr bool operator<(const Result<T, HasValue>& lhs,
                         const Result<U, HasValue>& rhs) noexcept {
  return !rhs.has_value()
             ? false
             : (!lhs.has_value() ? true : static_cast<bool>(*lhs < *rhs));
}

/// @copydoc operator<(const Result<T, HasValue>&, const Result<U, HasValue>&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::IsLessEqualComparable<T, U>::value,
                           int> = 0>
constexpr bool operator<=(const Result<T, HasValue>& lhs,
                          const Result<U, HasValue>& rhs) noexcept {
  return !lhs.has_value()
             ? true
             : (!rhs.has_value() ? false : static_cast<bool>(*lhs <= *rhs));
}

/// @copydoc operator<(const Result<T, HasValue>&, const Result<U, HasValue>&)
template <
    typename T,
    typename U,
    std::enable_if_t<internal_result::IsGreaterThanComparable<T, U>::value,
                     int> = 0>
constexpr bool operator>(const Result<T, HasValue>& lhs,
                         const Result<U, HasValue>& rhs) noexcept {
  return !lhs.has_value()
             ? false
             : (!rhs.has_value() ? true : static_cast<bool>(*lhs > *rhs));
}

/// @copydoc operator<(const Result<T, HasValue>&, const Result<U, HasValue>&)
template <
    typename T,
    typename U,
    std::enable_if_t<internal_result::IsGreaterEqualComparable<T, U>::value,
                     int> = 0>
constexpr bool operator>=(const Result<T, HasValue>& lhs,
                          const Result<U, HasValue>& rhs) noexcept {
  return !rhs.has_value()
             ? true
             : (!lhs.has_value() ? false : static_cast<bool>(*lhs >= *rhs));
}

#ifdef __cpp_lib_three_way_comparison
/// Three-way comparison between two `Optional` (`Result<T, HasValue>`) objects.
template <typename T, std::three_way_comparable_with<T> U>
constexpr std::compare_three_way_result_t<T, U> operator<=>(
    const Result<T, HasValue>& lhs, const Result<U, HasValue>& rhs) noexcept {
  return lhs.has_value() && rhs.has_value()
             ? *lhs <=> *rhs
             : lhs.has_value() <=> rhs.has_value();
}
#endif  // __cpp_lib_three_way_comparison

/// Compares an `Optional<T>` (`Result<T, HasValue>`) with `std::nullopt`.
template <typename T>
constexpr bool operator==(const Result<T, HasValue>& lhs,
                          std::nullopt_t) noexcept {
  return !lhs.has_value();
}
#ifdef __cpp_lib_three_way_comparison
/// @copydoc operator==(const Result<T, HasValue>&, std::nullopt_t)
template <typename T>
constexpr std::strong_ordering operator<=>(const Result<T, HasValue>& lhs,
                                           std::nullopt_t) noexcept {
  return lhs.has_value() <=> false;
}
#else
/// @copydoc operator==(const Result<T, HasValue>&, std::nullopt_t)
template <typename T>
constexpr bool operator==(std::nullopt_t,
                          const Result<T, HasValue>& rhs) noexcept {
  return !rhs.has_value();
}
/// @copydoc operator==(const Result<T, HasValue>&, std::nullopt_t)
template <typename T>
constexpr bool operator!=(const Result<T, HasValue>& lhs,
                          std::nullopt_t) noexcept {
  return lhs.has_value();
}
/// @copydoc operator==(const Result<T, HasValue>&, std::nullopt_t)
template <typename T>
constexpr bool operator!=(std::nullopt_t,
                          const Result<T, HasValue>& rhs) noexcept {
  return rhs.has_value();
}
/// @copydoc operator==(const Result<T, HasValue>&, std::nullopt_t)
template <typename T>
constexpr bool operator<(const Result<T, HasValue>&, std::nullopt_t) noexcept {
  return false;
}
/// @copydoc operator==(const Result<T, HasValue>&, std::nullopt_t)
template <typename T>
constexpr bool operator<(std::nullopt_t,
                         const Result<T, HasValue>& rhs) noexcept {
  return rhs.has_value();
}
/// @copydoc operator==(const Result<T, HasValue>&, std::nullopt_t)
template <typename T>
constexpr bool operator<=(const Result<T, HasValue>& lhs,
                          std::nullopt_t) noexcept {
  return !lhs.has_value();
}
/// @copydoc operator==(const Result<T, HasValue>&, std::nullopt_t)
template <typename T>
constexpr bool operator<=(std::nullopt_t, const Result<T, HasValue>&) noexcept {
  return true;
}
/// @copydoc operator==(const Result<T, HasValue>&, std::nullopt_t)
template <typename T>
constexpr bool operator>(const Result<T, HasValue>& lhs,
                         std::nullopt_t) noexcept {
  return lhs.has_value();
}
/// @copydoc operator==(const Result<T, HasValue>&, std::nullopt_t)
template <typename T>
constexpr bool operator>(std::nullopt_t, const Result<T, HasValue>&) noexcept {
  return false;
}
/// @copydoc operator==(const Result<T, HasValue>&, std::nullopt_t)
template <typename T>
constexpr bool operator>=(const Result<T, HasValue>&, std::nullopt_t) noexcept {
  return true;
}
/// @copydoc operator==(const Result<T, HasValue>&, std::nullopt_t)
template <typename T>
constexpr bool operator>=(std::nullopt_t,
                          const Result<T, HasValue>& rhs) noexcept {
  return !rhs.has_value();
}
#endif  // __cpp_lib_three_way_comparison

/// Compares an `Optional<T>` (`Result<T, HasValue>`) with a `std::optional<U>`.
template <typename T,
          typename U,
          std::enable_if_t<internal_result::IsEqualityComparable<T, U>::value,
                           int> = 0>
constexpr bool operator==(const Result<T, HasValue>& lhs,
                          const std::optional<U>& rhs) noexcept {
  if (lhs.has_value() != rhs.has_value()) {
    return false;
  }
  return !lhs.has_value() || static_cast<bool>(*lhs == *rhs);
}
/// @copydoc operator==(const Result<T, HasValue>&, const std::optional<U>&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::IsEqualityComparable<U, T>::value,
                           int> = 0>
constexpr bool operator==(const std::optional<U>& lhs,
                          const Result<T, HasValue>& rhs) noexcept {
  if (lhs.has_value() != rhs.has_value()) {
    return false;
  }
  return !lhs.has_value() || static_cast<bool>(*lhs == *rhs);
}
/// @copydoc operator==(const Result<T, HasValue>&, const std::optional<U>&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::IsNotEqualComparable<T, U>::value,
                           int> = 0>
constexpr bool operator!=(const Result<T, HasValue>& lhs,
                          const std::optional<U>& rhs) noexcept {
  if (lhs.has_value() != rhs.has_value()) {
    return true;
  }
  if (!lhs.has_value()) {
    return false;
  }
  if constexpr (internal_result::IsInequalityComparable<T, U>::value) {
    return static_cast<bool>(*lhs != *rhs);
  } else {
    return !static_cast<bool>(*lhs == *rhs);
  }
}
/// @copydoc operator==(const Result<T, HasValue>&, const std::optional<U>&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::IsNotEqualComparable<U, T>::value,
                           int> = 0>
constexpr bool operator!=(const std::optional<U>& lhs,
                          const Result<T, HasValue>& rhs) noexcept {
  if (lhs.has_value() != rhs.has_value()) {
    return true;
  }
  if (!lhs.has_value()) {
    return false;
  }
  if constexpr (internal_result::IsInequalityComparable<U, T>::value) {
    return static_cast<bool>(*lhs != *rhs);
  } else {
    return !static_cast<bool>(*lhs == *rhs);
  }
}
/// @copydoc operator==(const Result<T, HasValue>&, const std::optional<U>&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::IsLessThanComparable<T, U>::value,
                           int> = 0>
constexpr bool operator<(const Result<T, HasValue>& lhs,
                         const std::optional<U>& rhs) noexcept {
  return !rhs.has_value()
             ? false
             : (!lhs.has_value() ? true : static_cast<bool>(*lhs < *rhs));
}
/// @copydoc operator==(const Result<T, HasValue>&, const std::optional<U>&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::IsLessThanComparable<U, T>::value,
                           int> = 0>
constexpr bool operator<(const std::optional<U>& lhs,
                         const Result<T, HasValue>& rhs) noexcept {
  return !rhs.has_value()
             ? false
             : (!lhs.has_value() ? true : static_cast<bool>(*lhs < *rhs));
}
/// @copydoc operator==(const Result<T, HasValue>&, const std::optional<U>&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::IsLessEqualComparable<T, U>::value,
                           int> = 0>
constexpr bool operator<=(const Result<T, HasValue>& lhs,
                          const std::optional<U>& rhs) noexcept {
  return !lhs.has_value()
             ? true
             : (!rhs.has_value() ? false : static_cast<bool>(*lhs <= *rhs));
}
/// @copydoc operator==(const Result<T, HasValue>&, const std::optional<U>&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::IsLessEqualComparable<U, T>::value,
                           int> = 0>
constexpr bool operator<=(const std::optional<U>& lhs,
                          const Result<T, HasValue>& rhs) noexcept {
  return !lhs.has_value()
             ? true
             : (!rhs.has_value() ? false : static_cast<bool>(*lhs <= *rhs));
}
/// @copydoc operator==(const Result<T, HasValue>&, const std::optional<U>&)
template <
    typename T,
    typename U,
    std::enable_if_t<internal_result::IsGreaterThanComparable<T, U>::value,
                     int> = 0>
constexpr bool operator>(const Result<T, HasValue>& lhs,
                         const std::optional<U>& rhs) noexcept {
  return !lhs.has_value()
             ? false
             : (!rhs.has_value() ? true : static_cast<bool>(*lhs > *rhs));
}
/// @copydoc operator==(const Result<T, HasValue>&, const std::optional<U>&)
template <
    typename T,
    typename U,
    std::enable_if_t<internal_result::IsGreaterThanComparable<U, T>::value,
                     int> = 0>
constexpr bool operator>(const std::optional<U>& lhs,
                         const Result<T, HasValue>& rhs) noexcept {
  return !lhs.has_value()
             ? false
             : (!rhs.has_value() ? true : static_cast<bool>(*lhs > *rhs));
}
/// @copydoc operator==(const Result<T, HasValue>&, const std::optional<U>&)
template <
    typename T,
    typename U,
    std::enable_if_t<internal_result::IsGreaterEqualComparable<T, U>::value,
                     int> = 0>
constexpr bool operator>=(const Result<T, HasValue>& lhs,
                          const std::optional<U>& rhs) noexcept {
  return !rhs.has_value()
             ? true
             : (!lhs.has_value() ? false : static_cast<bool>(*lhs >= *rhs));
}
/// @copydoc operator==(const Result<T, HasValue>&, const std::optional<U>&)
template <
    typename T,
    typename U,
    std::enable_if_t<internal_result::IsGreaterEqualComparable<U, T>::value,
                     int> = 0>
constexpr bool operator>=(const std::optional<U>& lhs,
                          const Result<T, HasValue>& rhs) noexcept {
  return !rhs.has_value()
             ? true
             : (!lhs.has_value() ? false : static_cast<bool>(*lhs >= *rhs));
}
#ifdef __cpp_lib_three_way_comparison
/// @copydoc operator==(const Result<T, HasValue>&, const std::optional<U>&)
template <typename T, std::three_way_comparable_with<T> U>
constexpr std::compare_three_way_result_t<T, U> operator<=>(
    const Result<T, HasValue>& lhs, const std::optional<U>& rhs) noexcept {
  return lhs.has_value() && rhs.has_value()
             ? *lhs <=> *rhs
             : lhs.has_value() <=> rhs.has_value();
}
/// @copydoc operator==(const Result<T, HasValue>&, const std::optional<U>&)
template <typename T, std::three_way_comparable_with<T> U>
constexpr std::compare_three_way_result_t<U, T> operator<=>(
    const std::optional<U>& lhs, const Result<T, HasValue>& rhs) noexcept {
  return lhs.has_value() && rhs.has_value()
             ? *lhs <=> *rhs
             : lhs.has_value() <=> rhs.has_value();
}
#endif  // __cpp_lib_three_way_comparison

/// Checks equality of a `Result<T, StatusType>` and a value. A `Result`
/// without a value never compares equal to a value. This overload is only
/// enabled if `T` is equality comparable with `U`, and `U` is not a `Result`,
/// status, or status code (unless `T` itself is `StatusType` or
/// `StatusType::Code`).
template <
    typename T,
    typename U,
    typename StatusType,
    std::enable_if_t<internal_result::kIsValueComparable<T, U, StatusType>,
                     int> = 0>
constexpr bool operator==(const Result<T, StatusType>& lhs,
                          const U& rhs) noexcept {
  return lhs.ok() && static_cast<bool>(*lhs == rhs);
}
/// @copydoc operator==(const Result<T, StatusType>&, const U&)
template <typename T,
          typename U,
          typename StatusType,
          std::enable_if_t<internal_result::kIsValueComparable<
                               T,
                               U,
                               StatusType,
                               internal_result::IsEqualityComparable<U, T>>,
                           int> = 0>
constexpr bool operator==(const U& lhs,
                          const Result<T, StatusType>& rhs) noexcept {
  return rhs.ok() && static_cast<bool>(lhs == *rhs);
}
/// @copydoc operator==(const Result<T, StatusType>&, const U&)
template <typename T,
          typename U,
          typename StatusType,
          std::enable_if_t<internal_result::kIsValueComparable<
                               T,
                               U,
                               StatusType,
                               internal_result::IsNotEqualComparable<T, U>>,
                           int> = 0>
constexpr bool operator!=(const Result<T, StatusType>& lhs,
                          const U& rhs) noexcept {
  if constexpr (internal_result::IsInequalityComparable<T, U>::value) {
    return !lhs.ok() || static_cast<bool>(*lhs != rhs);
  } else {
    return !(lhs == rhs);
  }
}
/// @copydoc operator==(const Result<T, StatusType>&, const U&)
template <typename T,
          typename U,
          typename StatusType,
          std::enable_if_t<internal_result::kIsValueComparable<
                               T,
                               U,
                               StatusType,
                               internal_result::IsNotEqualComparable<U, T>>,
                           int> = 0>
constexpr bool operator!=(const U& lhs,
                          const Result<T, StatusType>& rhs) noexcept {
  if constexpr (internal_result::IsInequalityComparable<U, T>::value) {
    return !rhs.ok() || static_cast<bool>(lhs != *rhs);
  } else {
    return !(lhs == rhs);
  }
}

/// Relational comparisons between an `Optional<T>` (`Result<T, HasValue>`) and
/// a value `U`. An empty `Optional` compares less than any value.
template <typename T,
          typename U,
          std::enable_if_t<internal_result::kIsValueComparable<
                               T,
                               U,
                               HasValue,
                               internal_result::IsLessThanComparable<T, U>>,
                           int> = 0>
constexpr bool operator<(const Result<T, HasValue>& lhs,
                         const U& rhs) noexcept {
  return lhs.has_value() ? static_cast<bool>(*lhs < rhs) : true;
}
/// @copydoc operator<(const Result<T, HasValue>&, const U&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::kIsValueComparable<
                               T,
                               U,
                               HasValue,
                               internal_result::IsLessThanComparable<U, T>>,
                           int> = 0>
constexpr bool operator<(const U& lhs,
                         const Result<T, HasValue>& rhs) noexcept {
  return rhs.has_value() ? static_cast<bool>(lhs < *rhs) : false;
}
/// @copydoc operator<(const Result<T, HasValue>&, const U&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::kIsValueComparable<
                               T,
                               U,
                               HasValue,
                               internal_result::IsLessEqualComparable<T, U>>,
                           int> = 0>
constexpr bool operator<=(const Result<T, HasValue>& lhs,
                          const U& rhs) noexcept {
  return lhs.has_value() ? static_cast<bool>(*lhs <= rhs) : true;
}
/// @copydoc operator<(const Result<T, HasValue>&, const U&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::kIsValueComparable<
                               T,
                               U,
                               HasValue,
                               internal_result::IsLessEqualComparable<U, T>>,
                           int> = 0>
constexpr bool operator<=(const U& lhs,
                          const Result<T, HasValue>& rhs) noexcept {
  return rhs.has_value() ? static_cast<bool>(lhs <= *rhs) : false;
}
/// @copydoc operator<(const Result<T, HasValue>&, const U&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::kIsValueComparable<
                               T,
                               U,
                               HasValue,
                               internal_result::IsGreaterThanComparable<T, U>>,
                           int> = 0>
constexpr bool operator>(const Result<T, HasValue>& lhs,
                         const U& rhs) noexcept {
  return lhs.has_value() ? static_cast<bool>(*lhs > rhs) : false;
}
/// @copydoc operator<(const Result<T, HasValue>&, const U&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::kIsValueComparable<
                               T,
                               U,
                               HasValue,
                               internal_result::IsGreaterThanComparable<U, T>>,
                           int> = 0>
constexpr bool operator>(const U& lhs,
                         const Result<T, HasValue>& rhs) noexcept {
  return rhs.has_value() ? static_cast<bool>(lhs > *rhs) : true;
}
/// @copydoc operator<(const Result<T, HasValue>&, const U&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::kIsValueComparable<
                               T,
                               U,
                               HasValue,
                               internal_result::IsGreaterEqualComparable<T, U>>,
                           int> = 0>
constexpr bool operator>=(const Result<T, HasValue>& lhs,
                          const U& rhs) noexcept {
  return lhs.has_value() ? static_cast<bool>(*lhs >= rhs) : false;
}
/// @copydoc operator<(const Result<T, HasValue>&, const U&)
template <typename T,
          typename U,
          std::enable_if_t<internal_result::kIsValueComparable<
                               T,
                               U,
                               HasValue,
                               internal_result::IsGreaterEqualComparable<U, T>>,
                           int> = 0>
constexpr bool operator>=(const U& lhs,
                          const Result<T, HasValue>& rhs) noexcept {
  return rhs.has_value() ? static_cast<bool>(lhs >= *rhs) : true;
}

#ifdef __cpp_lib_three_way_comparison
/// Three-way comparison between an `Optional<T>` (`Result<T, HasValue>`) and a
/// value `U`.
///
/// `std::three_way_comparable_with` is checked last so that the
/// `kIsValueComparable` exclusions (`Result`, `std::optional`,
/// `std::nullopt_t`) short-circuit first; otherwise checking `U <=> U` for `U =
/// Optional<V>` would recurse into this overload's own constraints.
template <typename T, typename U>
  requires(
      internal_result::kIsValueComparable<T, U, HasValue, std::true_type> &&
      std::three_way_comparable_with<T, U>)
constexpr std::compare_three_way_result_t<T, U> operator<=>(
    const Result<T, HasValue>& lhs, const U& rhs) noexcept {
  return lhs.has_value() ? *lhs <=> rhs : std::strong_ordering::less;
}
#endif  // __cpp_lib_three_way_comparison

/// @endmodule

namespace internal {

template <typename T, typename StatusType>
constexpr StatusType ConvertToStatus(
    const Result<T, StatusType>& result) noexcept {
  static_assert(
      !std::is_same_v<std::remove_cv_t<T>, StatusType>,
      "PW_TRY, PW_CHECK_OK, and PW_ASSERT_OK cannot be used directly on "
      "pw::Result<StatusType, StatusType> because both the Result and its "
      "contained value have a status; pass result.status() or *result instead");
  return result.status();
}

template <typename T, typename StatusType>
constexpr T&& ConvertToValue(Result<T, StatusType>& result) noexcept {
  return std::move(result.data());
}

}  // namespace internal

namespace internal_result {

// Base templates for `std::hash<Result<T, StatusType>>`. `std::hash` is
// enabled when `T` is hashable or `void`, and disabled otherwise.

// Enabled base: hashes `*result` if `ok()`, otherwise the status code.
template <typename T,
          typename StatusType,
          bool kEnabled = std::is_default_constructible_v<
              std::hash<std::remove_const_t<T>>>>
struct ResultHashBase {
  constexpr size_t operator()(const Result<T, StatusType>& result) const
      noexcept(noexcept(std::hash<std::remove_const_t<T>>{}(*result))) {
    return result.ok()
               ? std::hash<std::remove_const_t<T>>{}(*result)
               : std::hash<typename StatusType::Code>{}(result.status().code());
  }
};

// Disabled base when `T` is not hashable (deletes special members).
template <typename T, typename StatusType>
struct ResultHashBase<T, StatusType, false> {
  ResultHashBase() = delete;
  ResultHashBase(const ResultHashBase&) = delete;
  ResultHashBase(ResultHashBase&&) = delete;
  ResultHashBase& operator=(const ResultHashBase&) = delete;
  ResultHashBase& operator=(ResultHashBase&&) = delete;
};

// `void` specialization: hashes the status code (`std::hash<void>` is
// disabled, so `kEnabled` is `false`).
template <typename StatusType>
struct ResultHashBase<void, StatusType, false> {
  constexpr size_t operator()(
      const Result<void, StatusType>& result) const noexcept {
    return std::hash<typename StatusType::Code>{}(result.status().code());
  }
};

}  // namespace internal_result

}  // namespace pw

namespace std {

// Enables using `pw::Result` and `pw::Optional` with standard hash containers.
template <typename T, typename StatusType>
struct hash<::pw::Result<T, StatusType>>
    : ::pw::internal_result::ResultHashBase<T, StatusType> {};

}  // namespace std
