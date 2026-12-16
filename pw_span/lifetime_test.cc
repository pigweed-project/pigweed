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

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "pw_compilation_testing/negative_compilation.h"
#include "pw_preprocessor/compiler.h"
#include "pw_span/cast.h"
#include "pw_span/internal/config.h"
#include "pw_span/span.h"
#include "pw_unit_test/framework.h"

namespace pw {
namespace {

#if defined(__cpp_lib_span) && __cpp_lib_span >= 202002L && \
    !PW_SPAN_ENABLE_ASSERTS &&                              \
    (!defined(_LIBCPP_VERSION) || _LIBCPP_VERSION >= 16000)
#define _PW_SPAN_USING_STD_SPAN 1
#else
#define _PW_SPAN_USING_STD_SPAN 0
#endif

// Enable -Wlifetime-safety in this test when supported by Clang so both
// positive non-dangling cases and negative use-after-scope cases are checked.
#if defined(__clang__) && defined(__has_warning)
#if __has_warning("-Wlifetime-safety")
#define _PW_HAS_LIFETIME_SAFETY 1
PW_MODIFY_DIAGNOSTICS_PUSH();
PW_MODIFY_DIAGNOSTIC_CLANG(error, "-Wlifetime-safety");
#else
#define _PW_HAS_LIFETIME_SAFETY 0
#endif
#else
#define _PW_HAS_LIFETIME_SAFETY 0
#endif

// Positive tests: valid non-dangling span conversions and helpers must not
// produce false-positive lifetime diagnostics.
span<const char> FromStringViewParam(std::string_view sv) {
  return span<const char>(sv);
}

span<const std::byte> ToConstByteSpan(span<std::byte> bytes) { return bytes; }

span<const std::byte> AsBytesFromParam(span<const int> values) {
  return as_bytes(values);
}

span<std::byte> AsWritableBytesFromParam(span<int> values) {
  return as_writable_bytes(values);
}

span<uint8_t> SpanCastFromParam(span<std::byte> bytes) {
  return span_cast<uint8_t>(bytes);
}

span<const uint8_t> ConstSpanCastFromParam(span<const std::byte> bytes) {
  return span_cast<uint8_t>(bytes);
}

TEST(SpanLifetimeTest, ValidStringViewConversion) {
  constexpr std::string_view kHello("Hello");
  auto s = span(std::string_view("Hello"));
  EXPECT_EQ(s.size(), kHello.size());
  EXPECT_EQ(FromStringViewParam(kHello).size(), kHello.size());
}

TEST(SpanLifetimeTest, ValidConstConversionAndHelpers) {
  std::array<int, 2> ints = {1, 2};
  std::array<std::byte, 4> bytes = {};
  span<const std::byte> const_bytes = ToConstByteSpan(span<std::byte>(bytes));
  EXPECT_EQ(const_bytes.size(), bytes.size());
  EXPECT_EQ(AsBytesFromParam(ints).size(), sizeof(ints));
  EXPECT_EQ(AsWritableBytesFromParam(ints).size(), sizeof(ints));
  EXPECT_EQ(SpanCastFromParam(bytes).size(), bytes.size());
  EXPECT_EQ(ConstSpanCastFromParam(bytes).size(), bytes.size());
}

#if PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if PW_NC_TEST(ReturnSpanOfLocalCArray)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] span<int> ReturnLocalArray() {
  int arr[4] = {1, 2, 3, 4};
  return span<int>(arr);
}
#elif PW_NC_TEST(ReturnSpanOfLocalStdArray)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] span<int> ReturnLocalStdArray() {
  std::array<int, 4> arr = {1, 2, 3, 4};
  return span<int>(arr);
}
#elif PW_NC_TEST(ReturnSpanCastOfLocalArray)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] span<uint8_t> ReturnLocalSpanCast() {
  std::byte buf[4] = {};
  return span_cast<uint8_t>(span<std::byte>(buf));
}
#elif PW_NC_TEST(ReturnConstSpanCastOfLocalArray)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] span<const uint8_t> ReturnLocalConstSpanCast() {
  const std::byte buf[4] = {};
  return span_cast<uint8_t>(span<const std::byte>(buf));
}
#endif  // PW_NC_TEST

#if !_PW_SPAN_USING_STD_SPAN
#if PW_NC_TEST(ReturnSpanOfLocalPointerAndSize)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] span<int> ReturnLocalPointer() {
  int value = 42;
  return span<int>(&value, 1);
}
#elif PW_NC_TEST(ReturnSpanOfLocalPointerRange)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] span<int> ReturnLocalRange() {
  int arr[4] = {1, 2, 3, 4};
  return span<int>(arr, arr + 4);
}
#elif PW_NC_TEST(ReturnAsBytesOfLocalArray)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] span<const std::byte> ReturnLocalAsBytes() {
  int arr[4] = {1, 2, 3, 4};
  return as_bytes(span<int>(arr));
}
#elif PW_NC_TEST(ReturnAsWritableBytesOfLocalArray)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] span<std::byte> ReturnLocalAsWritableBytes() {
  int arr[4] = {1, 2, 3, 4};
  return as_writable_bytes(span<int>(arr));
}
#endif  // PW_NC_TEST
#endif  // !_PW_SPAN_USING_STD_SPAN

#if _PW_HAS_LIFETIME_SAFETY
#if PW_NC_TEST(UseAfterScopeLocalArray)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] int UseAfterScopeLocalArray() {
  span<int> s;
  {
    int arr[4] = {1, 2, 3, 4};
    s = span<int>(arr);
  }
  return s[0];
}
#endif  // PW_NC_TEST
#endif  // _PW_HAS_LIFETIME_SAFETY

#endif  // PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if _PW_HAS_LIFETIME_SAFETY
PW_MODIFY_DIAGNOSTICS_POP();
#endif

}  // namespace
}  // namespace pw
