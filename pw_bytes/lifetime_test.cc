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

#include "pw_bytes/byte_builder.h"
#include "pw_bytes/span.h"
#include "pw_compilation_testing/negative_compilation.h"
#include "pw_preprocessor/compiler.h"
#include "pw_unit_test/framework.h"

namespace {

using pw::ByteBuilder;
using pw::ByteSpan;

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
const std::byte* PutChainedData(ByteSpan ext) {
  return ByteBuilder(ext).PutUint8(42).data();
}

ByteBuilder::const_iterator BeginFromExternal(ByteSpan ext) {
  return ByteBuilder(ext).begin();
}

TEST(BytesLifetimeTest, ValidByteBuilderPatterns) {
  std::array<std::byte, 16> ext{};
  const std::byte* data = PutChainedData(ext);
  EXPECT_EQ(data[0], std::byte{42});

  ByteBuilder bb(ext);
  bb.PutUint8(10).PutUint8(20);
  auto it = bb.begin();
  EXPECT_EQ(*(it + 1), std::byte{20});
  EXPECT_EQ(*(1 + it), std::byte{20});

  auto ext_it = BeginFromExternal(ext);
  EXPECT_NE(ext_it, ByteBuilder::const_iterator());
}

#if PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if PW_NC_TEST(ReturnDanglingByteBufferData)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const std::byte* ReturnDanglingByteBufferData() {
  pw::ByteBuffer<16> bb;
  bb.PutUint8(1);
  return bb.data();
}
#elif PW_NC_TEST(ReturnDanglingByteBufferBegin)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] ByteBuilder::const_iterator ReturnDanglingByteBufferBegin() {
  pw::ByteBuffer<16> bb;
  bb.PutUint8(1);
  return bb.begin();
}
#elif PW_NC_TEST(ReturnDanglingByteBufferEnd)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] ByteBuilder::const_iterator ReturnDanglingByteBufferEnd() {
  pw::ByteBuffer<16> bb;
  bb.PutUint8(1);
  return bb.end();
}
#elif PW_NC_TEST(ReturnDanglingByteBufferFront)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const std::byte& ReturnDanglingByteBufferFront() {
  pw::ByteBuffer<16> bb;
  bb.PutUint8(1);
  return bb.front();
}
#elif PW_NC_TEST(ReturnDanglingByteBufferBack)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const std::byte& ReturnDanglingByteBufferBack() {
  pw::ByteBuffer<16> bb;
  bb.PutUint8(1);
  return bb.back();
}
#elif PW_NC_TEST(ReturnDanglingByteBufferAssign)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::ByteBuffer<16>& ReturnDanglingByteBufferAssign(
    const pw::ByteBuffer<8>& other) {
  pw::ByteBuffer<16> bb;
  return bb.assign(other);
}
#elif PW_NC_TEST(ReturnDanglingByteBufferAppend)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::ByteBuffer<16>& ReturnDanglingByteBufferAppend() {
  pw::ByteBuffer<16> bb;
  return bb.append(1, std::byte{1});
}
#elif PW_NC_TEST(ReturnDanglingByteBuilderAppend)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] ByteBuilder& ReturnDanglingByteBuilderAppend(ByteSpan ext) {
  ByteBuilder bb(ext);
  return bb.append(1, std::byte{1});
}
#elif PW_NC_TEST(ReturnDanglingByteBuilderPutUint8)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] ByteBuilder& ReturnDanglingByteBuilderPutUint8(ByteSpan ext) {
  ByteBuilder bb(ext);
  return bb.PutUint8(1);
}
#elif PW_NC_TEST(ReturnDanglingByteBuilderLocalBufferBegin)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] ByteBuilder::const_iterator
ReturnDanglingByteBuilderLocalBufferBegin() {
  std::array<std::byte, 16> buf{};
  return ByteBuilder(buf).begin();
}
#elif PW_NC_TEST(ReturnDanglingByteBuilderLocalBufferData)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const std::byte* ReturnDanglingByteBuilderLocalBufferData() {
  std::array<std::byte, 16> buf{};
  return ByteBuilder(buf).data();
}
#endif  // PW_NC_TEST

#if _PW_HAS_LIFETIME_SAFETY
#if PW_NC_TEST(UseAfterScopeByteBuilderLocalBufferIterator)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] std::byte UseAfterScopeByteBuilderLocalBufferIterator() {
  ByteBuilder::iterator it;
  {
    std::array<std::byte, 16> buf{};
    ByteBuilder bb(buf);
    bb.PutUint8(1);
    it = bb.begin();
  }
  return *it;
}
#elif PW_NC_TEST(UseAfterScopeByteBufferIterator)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] std::byte UseAfterScopeByteBufferIterator() {
  ByteBuilder::iterator it;
  {
    pw::ByteBuffer<16> bb;
    bb.PutUint8(1);
    it = bb.begin();
  }
  return *it;
}
#elif PW_NC_TEST(UseAfterScopeByteBufferIteratorPlusInt)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] std::byte UseAfterScopeByteBufferIteratorPlusInt() {
  ByteBuilder::iterator it;
  {
    pw::ByteBuffer<16> bb;
    bb.PutUint8(1).PutUint8(2);
    it = 1 + bb.begin();
  }
  return *it;
}
#endif  // PW_NC_TEST
#endif  // _PW_HAS_LIFETIME_SAFETY

#endif  // PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if _PW_HAS_LIFETIME_SAFETY
PW_MODIFY_DIAGNOSTICS_POP();
#endif

}  // namespace
