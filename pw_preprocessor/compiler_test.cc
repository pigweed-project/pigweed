// Copyright 2021 The Pigweed Authors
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

#include "pw_preprocessor/compiler.h"

#include <array>
#include <cstdint>

#include "pw_compilation_testing/negative_compilation.h"
#include "pw_unit_test/framework.h"

namespace pw::preprocessor {
namespace {

PW_MODIFY_DIAGNOSTICS_PUSH();
PW_MODIFY_DIAGNOSTIC(ignored, "-Wunused-variable");

int this_variable_is_unused;

PW_MODIFY_DIAGNOSTICS_POP();

class Foo {
  PW_MODIFY_DIAGNOSTICS_PUSH();
  PW_MODIFY_DIAGNOSTIC(ignored, "-Wunused");

  int this_field_is_unused;

  PW_MODIFY_DIAGNOSTICS_POP();
};

TEST(CompilerMacros, ModifyDiagnostics) {
  PW_MODIFY_DIAGNOSTICS_PUSH();
  PW_MODIFY_DIAGNOSTIC(ignored, "-Wunused-variable");

  int this_variable_also_is_unused;

  PW_MODIFY_DIAGNOSTICS_POP();
}

TEST(CompilerMacros, ModifyDiagnosticsClangGcc) {
  PW_MODIFY_DIAGNOSTICS_PUSH();
  PW_MODIFY_DIAGNOSTIC_GCC(ignored, "-Wunused-variable");
  PW_MODIFY_DIAGNOSTIC_CLANG(ignored, "-Wunused-variable");

  int this_variable_also_is_unused;

  PW_MODIFY_DIAGNOSTICS_POP();
}

template <typename T, typename U = int>
class GenericTemplate;

template <typename T>
using IntTemplate = GenericTemplate<T, int>;

template <typename T, typename U>
class PW_ATTRIBUTE_PREFERRED_NAME(IntTemplate<T>) GenericTemplate {
 public:
  constexpr explicit GenericTemplate(T value) : value_(value) {}
  constexpr T value() const { return value_; }

 private:
  T value_;
};

TEST(CompilerMacros, PreferredName) {
  IntTemplate<int> instance(42);
  EXPECT_EQ(instance.value(), 42);
}

// Exercise PW_ALWAYS_INLINE macro expansion on constexpr and inline functions.
PW_ALWAYS_INLINE constexpr int AlwaysInlineAdd(int a, int b) { return a + b; }

PW_ALWAYS_INLINE inline int AlwaysInlineMul(int a, int b) { return a * b; }

TEST(CompilerMacros, AlwaysInline) {
  static_assert(AlwaysInlineAdd(2, 3) == 5);
  EXPECT_EQ(AlwaysInlineMul(3, 4), 12);
}

class PW_ATTRIBUTE_CORO_RETURN_TYPE PW_ATTRIBUTE_CORO_LIFETIME_BOUND
    FakeCoroReturnType {
 public:
  constexpr explicit FakeCoroReturnType(int value) : value_(value) {}
  constexpr int value() const { return value_; }

 private:
  int value_;
};

PW_ATTRIBUTE_CORO_WRAPPER constexpr FakeCoroReturnType MakeFakeCoro(
    const int& value) {
  return FakeCoroReturnType(value);
}

PW_ATTRIBUTE_CORO_WRAPPER
PW_ATTRIBUTE_CORO_DISABLE_LIFETIME_BOUND constexpr FakeCoroReturnType
MakeFakeCoroCopied(const int& value) {
  return FakeCoroReturnType(value);
}

TEST(CompilerMacros, CoroutineLifetimeAttributes) {
  constexpr int kLvalue = 7;
  FakeCoroReturnType wrapped = MakeFakeCoro(kLvalue);
  EXPECT_EQ(wrapped.value(), kLvalue);

  FakeCoroReturnType disabled = MakeFakeCoroCopied(/*value=*/11);
  EXPECT_EQ(disabled.value(), 11);
}

TEST(CompilerMacros, HasBuiltin) {
  static_assert(PW_HAS_BUILTIN(__pw_nonexistent_builtin) == 0);
#if PW_HAS_BUILTIN(__pw_nonexistent_builtin)
  static_assert(PW_HAS_BUILTIN(__pw_nonexistent_builtin) == 0,
                "Nonexistent builtin should not be reported as available");
#endif

#ifdef __has_builtin
  static_assert(PW_HAS_BUILTIN(__builtin_unreachable) ==
                __has_builtin(__builtin_unreachable));
#else
  static_assert(PW_HAS_BUILTIN(__builtin_unreachable) == 0);
#endif  // __has_builtin
}

#if defined(__clang__) && PW_HAVE_ATTRIBUTE(unsafe_buffer_usage)
PW_MODIFY_DIAGNOSTICS_PUSH();
PW_MODIFY_DIAGNOSTIC_CLANG(error, "-Wunsafe-buffer-usage");
#endif  // defined(__clang__) && PW_HAVE_ATTRIBUTE(unsafe_buffer_usage)

int ReadAtIndex(const int* ptr, int index) {
  // SAFETY: Callers pass a pointer to `kValues` and a valid index.
  return PW_UNSAFE_BUFFERS(ptr[index]);
}

int ReadWithPointerArithmetic(const int* ptr, int offset) {
  // SAFETY: Callers pass a pointer to `kValues` and a valid offset.
  return PW_UNSAFE_BUFFERS(*(ptr + offset));
}

TEST(CompilerMacros, UnsafeBuffersExpression) {
  constexpr std::array<int, 3> kValues = {10, 20, 30};
  EXPECT_EQ(ReadAtIndex(kValues.data(), 2), 30);
  EXPECT_EQ(ReadWithPointerArithmetic(kValues.data(), 1), 20);
}

TEST(CompilerMacros, UnsafeBuffersStatements) {
  constexpr std::array<int, 3> kValues = {10, 20, 30};
  const int* ptr = kValues.data();
  // SAFETY: `ptr` points to 3 elements; advancing by 1 stays in bounds.
  PW_UNSAFE_BUFFERS(ptr += 1;)
  // SAFETY: `ptr` points to the last 2 elements of `kValues`.
  PW_UNSAFE_BUFFERS(int first = ptr[0], second = ptr[1];)
  EXPECT_EQ(first, 20);
  EXPECT_EQ(second, 30);
}

TEST(CompilerMacros, UnsafeBuffersRegion) {
  constexpr std::array<int, 3> kValues = {10, 20, 30};
  const int* base = kValues.data();
  // SAFETY: Offsets 1 and 2 are within `kValues` (size 3).
  PW_UNSAFE_BUFFERS_BEGIN
  const int* shifted = base + 1;
  int sum = shifted[0] + shifted[1];
  PW_UNSAFE_BUFFERS_END
  EXPECT_EQ(sum, 50);
}

#if defined(__clang__) && PW_HAVE_ATTRIBUTE(unsafe_buffer_usage)

#if PW_NC_TEST(UnsafeBuffersUnsuppressedFails)
PW_NC_EXPECT_CLANG("Wunsafe-buffer-usage");
[[maybe_unused]] int UnsuppressedPointerSubscript(const int* ptr) {
  return ptr[1];
}
#elif PW_NC_TEST(UnsafeBuffersRestoresChecking)
PW_NC_EXPECT_CLANG("Wunsafe-buffer-usage");
[[maybe_unused]] int UnsuppressedAfterMacro(const int* ptr) {
  return PW_UNSAFE_BUFFERS(ptr[0]) + ptr[1];
}
#elif PW_NC_TEST(UnsafeBuffersEndRestoresChecking)
PW_NC_EXPECT_CLANG("Wunsafe-buffer-usage");
[[maybe_unused]] int UnsuppressedAfterEnd(const int* ptr) {
  PW_UNSAFE_BUFFERS_BEGIN
  int a = ptr[0];
  PW_UNSAFE_BUFFERS_END
  return a + ptr[1];
}
#elif PW_NC_TEST(UnsafeBuffersNestedRegionFails)
PW_NC_EXPECT_CLANG("unsafe_buffer_usage");
[[maybe_unused]] int NestedUnsafeBuffers(const int* ptr) {
  PW_UNSAFE_BUFFERS_BEGIN
  return PW_UNSAFE_BUFFERS(ptr[0]);
  PW_UNSAFE_BUFFERS_END
}
#endif  // PW_NC_TEST

PW_MODIFY_DIAGNOSTICS_POP();
#endif  // defined(__clang__) && PW_HAVE_ATTRIBUTE(unsafe_buffer_usage)

}  // namespace
}  // namespace pw::preprocessor
