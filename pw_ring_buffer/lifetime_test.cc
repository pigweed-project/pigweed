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

#include "pw_compilation_testing/negative_compilation.h"
#include "pw_preprocessor/compiler.h"
#include "pw_ring_buffer/prefixed_entry_ring_buffer.h"
#include "pw_span/span.h"
#include "pw_unit_test/framework.h"

namespace {

using pw::ring_buffer::PrefixedEntryRingBuffer;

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
TEST(RingBufferLifetimeTest, ValidRingBufferIteration) {
  std::array<std::byte, 64> storage{};
  PrefixedEntryRingBuffer rb;
  PW_TEST_ASSERT_OK(rb.SetBuffer(storage));

  const std::array<std::byte, 3> payload = {
      std::byte{1}, std::byte{2}, std::byte{3}};
  PW_TEST_ASSERT_OK(rb.PushBack(payload));

  size_t count = 0;
  for (const auto entry : rb) {
    EXPECT_EQ(entry.buffer.size(), 3u);
    ++count;
  }
  EXPECT_EQ(count, 1u);
}

#if PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if PW_NC_TEST(ReturnDanglingBasicIteratorDeref)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const pw::ring_buffer::PrefixedEntryRingBufferMulti::Entry<
    false>&
ReturnDanglingBasicIteratorDeref(
    pw::ring_buffer::PrefixedEntryRingBufferMulti& rb) {
  auto it = rb.begin();
  return *it;
}
#elif PW_NC_TEST(ReturnDanglingBasicIteratorArrow)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const pw::ring_buffer::PrefixedEntryRingBufferMulti::Entry<
    false>*
ReturnDanglingBasicIteratorArrow(
    pw::ring_buffer::PrefixedEntryRingBufferMulti& rb) {
  auto it = rb.begin();
  return it.operator->();
}
#elif PW_NC_TEST(ReturnDanglingRingBufferMultiBegin)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::ring_buffer::PrefixedEntryRingBufferMulti::iterator
ReturnDanglingRingBufferMultiBegin(pw::span<std::byte> storage) {
  pw::ring_buffer::PrefixedEntryRingBufferMulti rb;
  rb.SetBuffer(storage);
  return rb.begin();
}
#elif PW_NC_TEST(ReturnDanglingRingBufferBegin)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] PrefixedEntryRingBuffer::iterator
ReturnDanglingRingBufferBegin(pw::span<std::byte> storage) {
  PrefixedEntryRingBuffer rb;
  rb.SetBuffer(storage);
  return rb.begin();
}
#endif  // PW_NC_TEST

#if _PW_HAS_LIFETIME_SAFETY
#if PW_NC_TEST(UseAfterScopeRingBufferMultiIterator)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] size_t UseAfterScopeRingBufferMultiIterator(
    pw::span<std::byte> storage) {
  pw::ring_buffer::PrefixedEntryRingBufferMulti::iterator it;
  {
    pw::ring_buffer::PrefixedEntryRingBufferMulti rb;
    rb.SetBuffer(storage);
    it = rb.begin();
  }
  return it->buffer.size();
}
#elif PW_NC_TEST(UseAfterScopeRingBufferIterator)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] size_t UseAfterScopeRingBufferIterator(
    pw::span<std::byte> storage) {
  PrefixedEntryRingBuffer::iterator it;
  {
    PrefixedEntryRingBuffer rb;
    rb.SetBuffer(storage);
    it = rb.begin();
  }
  return it->buffer.size();
}
#endif  // PW_NC_TEST
#endif  // _PW_HAS_LIFETIME_SAFETY

#endif  // PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if _PW_HAS_LIFETIME_SAFETY
PW_MODIFY_DIAGNOSTICS_POP();
#endif

}  // namespace
