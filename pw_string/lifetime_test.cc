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
#include <string_view>

#include "pw_compilation_testing/negative_compilation.h"
#include "pw_preprocessor/compiler.h"
#include "pw_span/span.h"
#include "pw_string/string.h"
#include "pw_string/string_builder.h"
#include "pw_unit_test/framework.h"

namespace {

using pw::InlineString;
using pw::MakeString;
using pw::StringBuilder;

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

// Positive tests: valid patterns must compile with 0 lifetime diagnostics.
std::string_view AppendChainedView(pw::span<char> ext) {
  return StringBuilder(ext).append("a").append("b").view();
}

std::string_view AppendImplicitStringView(pw::span<char> ext) {
  return StringBuilder(ext).append("a");
}

TEST(StringLifetimeTest, ValidMakeStringAndStringBuilderPatterns) {
  auto made = MakeString("hello", " ", 42);
  EXPECT_EQ(made.view(), "hello 42");

  std::array<char, 16> ext{};
  EXPECT_EQ(AppendChainedView(ext), "ab");
  EXPECT_EQ(AppendImplicitStringView(ext), "a");
}

TEST(StringLifetimeTest,
     ValidInlineStringIteratorArithmeticAndConstConversion) {
  InlineString<8> s("abcd");
  InlineString<8>::iterator it = s.begin();
  InlineString<8>::const_iterator cit = it + 1;
  EXPECT_EQ(*cit, 'b');
  EXPECT_EQ(*(1 + it), 'b');
  EXPECT_EQ(*(cit - 1), 'a');
  InlineString<8>::const_iterator cit2 = it;
  EXPECT_EQ(*cit2, 'a');
}

#if PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if PW_NC_TEST(ReturnDanglingStringBufferView)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] std::string_view ReturnDanglingStringBufferView() {
  pw::StringBuffer<16> sb;
  sb << "hi";
  return sb.view();
}
#elif PW_NC_TEST(ReturnDanglingStringBufferCStr)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const char* ReturnDanglingStringBufferCStr() {
  pw::StringBuffer<16> sb;
  sb << "hi";
  return sb.c_str();
}
#elif PW_NC_TEST(ReturnDanglingStringBufferData)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const char* ReturnDanglingStringBufferData() {
  pw::StringBuffer<16> sb;
  sb << "hi";
  return sb.data();
}
#elif PW_NC_TEST(ReturnDanglingStringBufferImplicitStringView)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] std::string_view
ReturnDanglingStringBufferImplicitStringView() {
  pw::StringBuffer<16> sb;
  sb << "hi";
  return sb;
}
#elif PW_NC_TEST(ReturnDanglingStringBufferAsBytes)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::span<const std::byte> ReturnDanglingStringBufferAsBytes() {
  pw::StringBuffer<16> sb;
  sb << "hi";
  return sb.as_bytes();
}
#elif PW_NC_TEST(ReturnDanglingStringBufferAssign)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::StringBuffer<16>& ReturnDanglingStringBufferAssign(
    const pw::StringBuffer<8>& other) {
  pw::StringBuffer<16> sb;
  return sb.assign(other);
}
#elif PW_NC_TEST(ReturnDanglingStringBufferAppend)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::StringBuffer<16>& ReturnDanglingStringBufferAppend() {
  pw::StringBuffer<16> sb;
  return sb.append("hi");
}
#elif PW_NC_TEST(ReturnDanglingStringBufferStream)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::StringBuffer<16>& ReturnDanglingStringBufferStream() {
  pw::StringBuffer<16> sb;
  return sb << "hi";
}
#elif PW_NC_TEST(ReturnDanglingStringBuilderAppend)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] StringBuilder& ReturnDanglingStringBuilderAppend(
    pw::span<char> ext) {
  StringBuilder sb(ext);
  return sb.append("hi");
}
#elif PW_NC_TEST(ReturnDanglingStringBuilderStream)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] StringBuilder& ReturnDanglingStringBuilderStream(
    pw::span<char> ext) {
  StringBuilder sb(ext);
  return sb << "hi";
}
#elif PW_NC_TEST(ReturnDanglingStringBuilderFormat)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] StringBuilder& ReturnDanglingStringBuilderFormat(
    pw::span<char> ext) {
  StringBuilder sb(ext);
  return sb.Format("%d", 1);
}
#elif PW_NC_TEST(ReturnDanglingStringBuilderLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] StringBuilder ReturnDanglingStringBuilderLocalBuffer() {
  std::array<char, 16> buf{};
  return StringBuilder(buf);
}
#elif PW_NC_TEST(ReturnDanglingInlineStringInsertRef)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] InlineString<8>& ReturnDanglingInlineStringInsertRef() {
  InlineString<8> s("ab");
  return s.insert(0, "x");
}
#elif PW_NC_TEST(ReturnDanglingInlineStringInsertIter)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] InlineString<8>::iterator
ReturnDanglingInlineStringInsertIter() {
  InlineString<8> s("ab");
  return s.insert(s.cbegin(), 'x');
}
#elif PW_NC_TEST(ReturnDanglingInlineStringEraseRef)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] InlineString<8>& ReturnDanglingInlineStringEraseRef() {
  InlineString<8> s("ab");
  return s.erase(0, 1);
}
#elif PW_NC_TEST(ReturnDanglingInlineStringEraseIter)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] InlineString<8>::iterator
ReturnDanglingInlineStringEraseIter() {
  InlineString<8> s("ab");
  return s.erase(s.cbegin());
}
#elif PW_NC_TEST(ReturnDanglingInlineStringAppend)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] InlineString<8>& ReturnDanglingInlineStringAppend() {
  InlineString<8> s("ab");
  return s.append("cd");
}
#elif PW_NC_TEST(ReturnDanglingInlineStringAssign)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] InlineString<8>& ReturnDanglingInlineStringAssign() {
  InlineString<8> s;
  return s.assign("cd");
}
#endif  // PW_NC_TEST

#if _PW_HAS_LIFETIME_SAFETY
#if PW_NC_TEST(UseAfterScopeInlineStringPtrIterator)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] char UseAfterScopeInlineStringPtrIterator() {
  InlineString<8>::iterator it;
  {
    InlineString<8> s("abcd");
    it = s.begin();
  }
  return *it;
}
#elif PW_NC_TEST(UseAfterScopeInlineStringPtrIteratorArithmetic)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] char UseAfterScopeInlineStringPtrIteratorArithmetic() {
  InlineString<8>::iterator it;
  {
    InlineString<8> s("abcd");
    it = s.begin() + 1;
  }
  return *it;
}
#elif PW_NC_TEST(UseAfterScopeInlineStringConstPtrIteratorConversion)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] char UseAfterScopeInlineStringConstPtrIteratorConversion() {
  InlineString<8>::const_iterator cit;
  {
    InlineString<8> s("abcd");
    InlineString<8>::iterator it = s.begin();
    cit = it;
  }
  return *cit;
}
#endif  // PW_NC_TEST
#endif  // _PW_HAS_LIFETIME_SAFETY

#endif  // PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if _PW_HAS_LIFETIME_SAFETY
PW_MODIFY_DIAGNOSTICS_POP();
#endif

}  // namespace
