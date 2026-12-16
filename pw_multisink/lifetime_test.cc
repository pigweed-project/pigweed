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

#include "pw_bytes/span.h"
#include "pw_compilation_testing/negative_compilation.h"
#include "pw_multisink/multisink.h"
#include "pw_preprocessor/compiler.h"
#include "pw_result/result.h"
#include "pw_unit_test/framework.h"

namespace {

using pw::ConstByteSpan;
using pw::Result;
using pw::multisink::MultiSink;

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
TEST(MultiSinkLifetimeTest, ValidMultiSinkPatterns) {
  std::array<std::byte, 128> sink_buf{};
  MultiSink sink(sink_buf);
  MultiSink::Drain drain;
  sink.AttachDrain(drain);

  const std::array<std::byte, 4> entry = {
      std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
  sink.HandleEntry(entry);

  size_t iterated = 0;
  for (ConstByteSpan item : sink.UnsafeIteration()) {
    EXPECT_EQ(item.size(), entry.size());
    ++iterated;
  }
  EXPECT_EQ(iterated, 1u);

  std::array<std::byte, 32> ext_buf{};
  uint32_t drain_drops = 0;
  uint32_t ingress_drops = 0;

  Result<MultiSink::Drain::PeekedEntry> peeked =
      drain.PeekEntry(ext_buf, drain_drops, ingress_drops);
  PW_TEST_ASSERT_OK(peeked);
  EXPECT_EQ(peeked.value().entry().size(), entry.size());

  Result<ConstByteSpan> popped =
      drain.PopEntry(ext_buf, drain_drops, ingress_drops);
  PW_TEST_ASSERT_OK(popped);
  EXPECT_EQ(popped.value().size(), entry.size());

  sink.DetachDrain(drain);
}

#if PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if PW_NC_TEST(ReturnDanglingMultiSinkLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] MultiSink ReturnDanglingMultiSinkLocalBuffer() {
  std::array<std::byte, 128> local_buf{};
  return MultiSink(local_buf);
}
#elif PW_NC_TEST(ReturnDanglingMultiSinkUnsafeIteration)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] MultiSink::UnsafeIterationWrapper
ReturnDanglingMultiSinkUnsafeIteration(pw::ByteSpan ext_buf) {
  MultiSink sink(ext_buf);
  return sink.UnsafeIteration();
}
#elif PW_NC_TEST(ReturnDanglingDrainPopEntryLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] Result<ConstByteSpan> ReturnDanglingDrainPopEntryLocalBuffer(
    MultiSink::Drain& drain) {
  std::array<std::byte, 32> local_buf{};
  uint32_t drain_drops = 0;
  uint32_t ingress_drops = 0;
  return drain.PopEntry(local_buf, drain_drops, ingress_drops);
}
#elif PW_NC_TEST(ReturnDanglingDrainPeekEntryLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] Result<MultiSink::Drain::PeekedEntry>
ReturnDanglingDrainPeekEntryLocalBuffer(MultiSink::Drain& drain) {
  std::array<std::byte, 32> local_buf{};
  uint32_t drain_drops = 0;
  uint32_t ingress_drops = 0;
  return drain.PeekEntry(local_buf, drain_drops, ingress_drops);
}
#elif PW_NC_TEST(ReturnDanglingMultiSinkIteratorDeref)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] ConstByteSpan& ReturnDanglingMultiSinkIteratorDeref(
    MultiSink& sink) {
  auto wrapper = sink.UnsafeIteration();
  auto it = wrapper.begin();
  return *it;
}
#elif PW_NC_TEST(ReturnDanglingMultiSinkIteratorArrow)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] ConstByteSpan* ReturnDanglingMultiSinkIteratorArrow(
    MultiSink& sink) {
  auto wrapper = sink.UnsafeIteration();
  auto it = wrapper.begin();
  return it.operator->();
}
#endif  // PW_NC_TEST

#endif  // PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if _PW_HAS_LIFETIME_SAFETY
PW_MODIFY_DIAGNOSTICS_POP();
#endif

}  // namespace
