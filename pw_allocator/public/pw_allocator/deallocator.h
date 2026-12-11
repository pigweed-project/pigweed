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
#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <type_traits>

#include "pw_allocator/capability.h"
#include "pw_allocator/config.h"
#include "pw_allocator/hardening.h"
#include "pw_allocator/layout.h"
#include "pw_assert/assert.h"
#include "pw_preprocessor/compiler.h"
#include "pw_result/result.h"
#include "pw_status/status.h"
#include "pw_status/status_with_size.h"

namespace pw {

/// @submodule{pw_allocator,impl}

/// Abstract interface for releasing memory.
class PW_ATTRIBUTE_OWNER Deallocator {
 public:
  using Capabilities = allocator::Capabilities;
  using Capability = allocator::Capability;
  using Layout = allocator::Layout;

  virtual ~Deallocator() = default;

  constexpr const Capabilities& capabilities() const
      PW_ATTRIBUTE_LIFETIME_BOUND {
    return capabilities_;
  }

  /// Returns whether a given capability is enabled for this object.
  constexpr bool HasCapability(Capability capability) const {
    return capabilities_.has(capability);
  }

  /// Returns whether the given object is the same as this one.
  ///
  /// This method is used instead of ``operator==`` in keeping with
  /// ``std::pmr::memory_resource::is_equal``. There currently is no
  /// corresponding virtual ``DoIsEqual``, as objects that would
  /// require ``dynamic_cast`` to properly determine equality are not supported.
  /// This method will allow the interface to remain unchanged should a future
  /// need for such objects arise.
  ///
  /// @param[in]  other       Object to compare with this object.
  bool IsEqual(const Deallocator& other) const { return this == &other; }

  /// Releases a previously-allocated block of memory.
  ///
  /// The given pointer must have been previously provided by this memory
  /// resource; otherwise the behavior is undefined.
  ///
  /// @param[in]  ptr           Pointer to previously-allocated memory.
  void Deallocate(void* ptr);

  /// Destroys the object and deallocates the associated memory.
  ///
  /// The given pointer must have been previously obtained from a call to
  /// ``New`` using the same object; otherwise the behavior is undefined.
  ///
  /// @warning As with `new`/`new[]` and `delete`/`delete[]`, it is an error to
  /// call a specialization of `Delete` other than the one that corresponds to
  /// the specialization of `New` that was used to allocate the object.
  ///
  /// It is especially important to avoid passing the pointer return by a call
  /// to `New<T[]>` or `New<T[kN]` to `Delete`, as this will only delete the
  /// first object in the array. For this reason, it is recommended to use
  /// `DeleteArray` or explicitly specify the array type as a template parameter
  /// to either `Delete<T[]>` or `Delete<T[kN]>`.
  ///
  /// Using an allocator with the `kImplementsGetRequestedLayout` capability and
  /// configuring the hardening level to `PW_ALLOCATOR_HARDENING_DEBUG` will
  /// detect such mismatches when `Delete` is called.
  ///
  /// @param[in] ptr      Pointer to previously-allocated object.
  /// @{
  template <typename T,
            int&... kExplicitGuard,
            std::enable_if_t<!std::is_array_v<T>, int> = 0>
  void Delete(T* ptr);

  template <typename T,
            int&... kExplicitGuard,
            typename ElementType = std::remove_extent_t<T>,
            std::enable_if_t<is_bounded_array_v<T>, int> = 0>
  void Delete(ElementType* ptr);

  template <typename T,
            int&... kExplicitGuard,
            typename ElementType = std::remove_extent_t<T>,
            std::enable_if_t<is_unbounded_array_v<T>, int> = 0>
  void Delete(ElementType* ptr, size_t count);
  /// @}

  /// Destroys the array and deallocates the associated memory.
  ///
  /// The given pointer must be to an array with `count` elements that was
  /// previously obtained from a call to `New` using the same object; otherwise
  /// the behavior is undefined.
  ///
  /// This method MUST be used to delete arrays with deallocators that do
  /// not have the capability to recover the layout that was used to request
  /// memory, i.e. `Capability::kImplementsGetRequestedLayout`.
  ///
  /// @param[in] ptr      Pointer to previously-allocated array.
  /// @param[in] count    Number of items in the array.
  template <typename ElementType>
  void DeleteArray(ElementType* ptr, size_t count);

  /// Invokes the destructor on the elements of the given array.
  ///
  /// This method is a no-op if this object is configured to skip destruction.
  ///
  /// @param[in] ptr      Pointer to previously-allocated array.
  /// @param[in] count    Number of items in the array.
  template <typename ElementType>
  void Destroy(ElementType* ptr, size_t count);

  /// Returns the total amount of memory provided by this object.
  ///
  /// This is an optional method. Some memory providers may not have an easily
  /// defined capacity, e.g. the system allocator. If implemented, the returned
  /// capacity may be less than the memory originally given to an allocator,
  /// e.g. if the allocator must align the region of memory, its capacity may be
  /// reduced.
  StatusWithSize GetCapacity() const;

  // TODO(b/548053990): Remove when downstream consumers migrate.
  static constexpr size_t kGetAllocatedUnsupported = size_t(-1);

  /// Returns the total bytes that have been allocated by this allocator, or
  /// `kGetAllocatedUnsupported` if this allocator does not track its total
  /// allocated bytes.
  ///
  /// @deprecated Use ``GetAllocatedBytes`` instead.
  size_t GetAllocated() const;

  /// Returns the total bytes that have been allocated by this allocator, or
  /// `std::nullopt` if this allocator does not track its total allocated bytes.
  std::optional<size_t> GetAllocatedBytes() const;

 protected:
  // There are downstream consumers that have implemented Allocators outside the
  // `pw` namespace, and that use unqualified names for `is_[un]bounded_array`.
  template <typename T>
  static constexpr bool is_bounded_array_v = ::pw::is_bounded_array_v<T>;

  template <typename T>
  static constexpr bool is_unbounded_array_v = ::pw::is_unbounded_array_v<T>;

  /// TODO(b/326509341): Remove when downstream consumers migrate.
  constexpr Deallocator() = default;

  explicit constexpr Deallocator(const Capabilities& capabilities)
      : capabilities_(capabilities) {}

  /// Indicates what kind of information to retrieve using `GetInfo`.
  ///
  /// Note that this enum is considered open, and may be extended in the future.
  /// As a result, implementers of `DoGetInfo` should include a default case
  /// that handles unrecognized info types. If building with `-Wswitch-enum`,
  /// you will also want to locally disable that diagnostic and build with
  /// `-Wswitch-default` instead, e.g.:
  ///
  /// @code{.cpp}
  /// class MyAllocator : public Allocator {
  ///  private:
  ///   Layout MyGetLayoutFromPointer(const void* ptr) {
  ///     …
  ///   }
  ///
  ///   Result<Layout> DoGetInfo(InfoType info_type, const void* ptr) override {
  ///     PW_MODIFY_DIAGNOSTICS_PUSH();
  ///     PW_MODIFY_DIAGNOSTIC(ignored, "-Wswitch-enum");
  ///     switch(info_type) {
  ///       case InfoType::kAllocatedLayoutOf:
  ///         return MyGetLayoutFromPointer(ptr);
  ///       default:
  ///         return Status::Unimplmented();
  ///     }
  ///     PW_MODIFY_DIAGNOSTICS_POP();
  ///   }
  /// };
  /// @endcode
  ///
  /// See also `GetInfo`.
  enum class InfoType {
    /// If supported, `GetInfo` will return `OK` with the `Layout` of the
    /// requested memory associated with the given pointer, or `NOT_FOUND` if
    /// the pointer is not recognized.
    ///
    /// The requested layout may differ from either the layout of usable memory,
    /// the layout of memory used to fulfill the request, or both.
    ///
    /// For example, it may have a smaller size than the usable memory if the
    /// latter was padded to an alignment boundary, or may have a less strict
    /// alignment than the actual memory.
    kRequestedLayoutOf,

    /// If supported, `GetInfo` will return `OK` with the `Layout` of the
    /// usable memory associated with the given pointer, or `NOT_FOUND` if
    /// the pointer is not recognized.

    /// The usable layout may from either the requested layout, the layout of
    /// memory used to fulfill the request, or both.
    ///
    /// For example, it may have a larger size than the requested layout if it
    /// was padded to an alignment boundary, but may be less than the acutal
    /// memory if the object includes some overhead for metadata.
    kUsableLayoutOf,

    /// If supported, `GetInfo` will return `OK` with the `Layout` of the
    /// allocated memory associated with the given pointer, or `NOT_FOUND` if
    /// the pointer is not recognized.
    ///
    /// The layout of memory used to fulfill a request may differ from either
    /// the requested layout, the layout of the usable memory, or both.
    ///
    /// For example, it may have a larger size than the requested layout or the
    /// layout of usable memory if the object includes some overhead for
    /// metadata.
    kAllocatedLayoutOf,

    /// If supported, `GetInfo` will return `OK` with a `Layout` whose size
    /// is the total number of bytes that can be allocated by this object, and
    /// whose alignment is the minimum alignment of any allocation.
    ///
    /// The given pointer is ignored.
    kCapacity,

    /// If supported, `GetInfo` will return `OK` with a default `Layout` if the
    /// given pointer was provided by this object, or `NOT_FOUND`.
    ///
    /// This MUST only be used to dispatch between two or more objects
    /// associated with non-overlapping regions of memory. Do NOT use it to
    /// determine if this object can deallocate pointers. Callers MUST only
    /// deallocate memory using the same ``Deallocator`` that provided it.
    kRecognizes,
  };

  /// Returns deallocator-specific information about allocations.
  ///
  /// Deallocators may support any number of `InfoType`s. See that type for what
  /// each supported type returns.
  ///
  /// @param  info_type       Type of information to query. See `InfoType`.
  /// @param  ptr             Pointer to allocated memory, if needed for the
  ///                         given `info_type`.
  ///
  /// @returns
  /// * @OK:                  Result contains the requested information.
  /// * @UNIMPLEMENTED:       Allocator does not support retrieving the
  ///                         requested information.
  /// * @FAILED_PRECONDITION: Allocator is not initialized yet.
  /// * @NOT_FOUND:           Given `info_type` requires a pointer, but the
  ///                         given `ptr` is not recognized as an allocation.
  /// * @DATA_LOSS:           Allocation given by pointer appears corrupted.
  /// * @INVALID_ARGUMENT:    Memory given by pointer isn't allocated.
  Result<Layout> GetInfo(InfoType info_type, const void* ptr) const {
    return DoGetInfo(info_type, ptr);
  }

  /// @copydoc GetInfo
  ///
  /// This method is protected in order to restrict it to object
  /// implementations. It is static and takes an ``deallocator`` parameter in
  /// order to allow forwarding allocators to call it on wrapped allocators.
  static Result<Layout> GetInfo(const Deallocator& deallocator,
                                InfoType info_type,
                                const void* ptr) {
    return deallocator.DoGetInfo(info_type, ptr);
  }

  // TODO(b/548053990): Remove when downstream consumers migrate.
  /// @copydoc Deallocator::GetAllocated
  virtual size_t DoGetAllocated() const { return kGetAllocatedUnsupported; }

  /// @copydoc Deallocator::GetAllocatedBytes
  virtual std::optional<size_t> DoGetAllocatedBytes() const
      PW_ALLOCATOR_LEGACY_DEFAULT_IMPL(std::nullopt);

  /// Convenience wrapper of `DoGetInfo` for getting the requested layout
  /// associated with a pointer.
  Result<Layout> GetRequestedLayout(const void* ptr) const {
    return DoGetInfo(InfoType::kRequestedLayoutOf, ptr);
  }

  /// Static version of `GetRequestedLayout` that allows forwarding allocators
  /// to call it on wrapped allocators.
  static Result<Layout> GetRequestedLayout(const Deallocator& deallocator,
                                           const void* ptr) {
    return deallocator.GetRequestedLayout(ptr);
  }

  /// Convenience wrapper of `DoGetInfo` for getting the usable layout
  /// associated with a pointer.
  Result<Layout> GetUsableLayout(const void* ptr) const {
    return DoGetInfo(InfoType::kUsableLayoutOf, ptr);
  }

  /// Static version of `GetUsableLayout` that allows forwarding allocators to
  /// call it on wrapped allocators.
  static Result<Layout> GetUsableLayout(const Deallocator& deallocator,
                                        const void* ptr) {
    return deallocator.GetUsableLayout(ptr);
  }

  /// Convenience wrapper of `DoGetInfo` for getting the allocated layout
  /// associated with a pointer.
  Result<Layout> GetAllocatedLayout(const void* ptr) const {
    return DoGetInfo(InfoType::kAllocatedLayoutOf, ptr);
  }

  /// Static version of `GetAllocatedLayout` that allows forwarding allocators
  /// to call it on wrapped allocators.
  static Result<Layout> GetAllocatedLayout(const Deallocator& deallocator,
                                           const void* ptr) {
    return deallocator.GetAllocatedLayout(ptr);
  }

  /// Convenience wrapper of `DoGetInfo` for getting whether the allocator
  /// recognizes a pointer.
  bool Recognizes(const void* ptr) const {
    return DoGetInfo(InfoType::kRecognizes, ptr).ok();
  }

  /// Static version of `Recognizes` that allows forwarding allocators to call
  /// it on wrapped allocators.
  static bool Recognizes(const Deallocator& deallocator, const void* ptr) {
    return deallocator.Recognizes(ptr);
  }

  /// @copydoc Deallocator::Deallocate
  virtual void DoDeallocate([[maybe_unused]] void* ptr) = 0;

  /// @copydoc Deallocator::GetInfo
  ///
  /// The default implementation simply returns UNIMPLEMENTED.
  virtual Result<Layout> DoGetInfo([[maybe_unused]] InfoType info_type,
                                   [[maybe_unused]] const void* ptr) const {
    return Status::Unimplemented();
  }

 private:
  const Capabilities capabilities_;
};

/// @endsubmodule

// Template method implementations.

template <typename T,
          int&... kExplicitGuard,
          std::enable_if_t<!std::is_array_v<T>, int>>
void Deallocator::Delete(T* ptr) {
  if constexpr (allocator::Hardening::kIncludesDebugChecks) {
    if (auto result = GetRequestedLayout(ptr); result.ok()) {
      if constexpr (std::is_final_v<T>) {
        PW_ASSERT(*result == Layout::Of<T>());
      } else {
        PW_ASSERT(result->size() >= sizeof(T) &&
                  result->alignment() >= alignof(T));
      }
    }
  }
  DeleteArray<T>(ptr, 1);
}

template <typename T,
          int&... kExplicitGuard,
          typename ElementType,
          std::enable_if_t<is_bounded_array_v<T>, int>>
void Deallocator::Delete(ElementType* ptr) {
  size_t count = std::extent_v<T>;
  if (count != 0) {
    DeleteArray<ElementType>(&ptr[0], count);
  }
}

template <typename T,
          int&... kExplicitGuard,
          typename ElementType,
          std::enable_if_t<is_unbounded_array_v<T>, int>>
void Deallocator::Delete(ElementType* ptr, size_t count) {
  DeleteArray<ElementType>(ptr, count);
}

template <typename ElementType>
void Deallocator::DeleteArray(ElementType* ptr, size_t count) {
  Destroy(ptr, count);
  Deallocate(ptr);
}

template <typename ElementType>
void Deallocator::Destroy(ElementType* ptr, size_t count) {
  if (!capabilities_.has(Capability::kSkipsDestroy)) {
    std::destroy_n(ptr, count);
  }
}

}  // namespace pw
