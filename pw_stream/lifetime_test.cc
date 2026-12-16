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

#include "pw_bytes/span.h"
#include "pw_compilation_testing/negative_compilation.h"
#include "pw_preprocessor/compiler.h"
#include "pw_span/span.h"
#include "pw_stream/interval_reader.h"
#include "pw_stream/limited_stream.h"
#include "pw_stream/memory_stream.h"
#include "pw_unit_test/framework.h"

namespace {

using pw::ByteSpan;
using pw::ConstByteSpan;
using pw::stream::IntervalReader;
using pw::stream::LimitedStreamWriter;
using pw::stream::MemoryReader;
using pw::stream::MemoryWriter;
using pw::stream::MemoryWriterBuffer;
using pw::stream::SeekableReader;
using pw::stream::Writer;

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
ConstByteSpan GetWrittenDataFromExternal(ByteSpan ext) {
  MemoryWriter writer(ext);
  return writer.WrittenData();
}

const std::byte* GetReaderDataFromExternal(ConstByteSpan ext) {
  return MemoryReader(ext).data();
}

IntervalReader OpenIntervalFromExternal(SeekableReader& ext_reader) {
  return IntervalReader::View(ext_reader, 0, 4).Open();
}

LimitedStreamWriter MakeLimitedWriterFromExternal(Writer& ext_writer) {
  return LimitedStreamWriter(ext_writer);
}

TEST(StreamLifetimeTest, ValidStreamPatterns) {
  std::array<std::byte, 16> ext{};
  EXPECT_EQ(GetWrittenDataFromExternal(ext).size(), 0u);
  EXPECT_EQ(GetReaderDataFromExternal(ext), ext.data());

  MemoryWriterBuffer<16> buf_writer;
  PW_TEST_EXPECT_OK(buf_writer.Write(std::byte{42}));
  EXPECT_EQ(buf_writer.WrittenData().size(), 1u);
  EXPECT_EQ(buf_writer[0], std::byte{42});

  MemoryReader ext_reader(ext);
  IntervalReader interval = OpenIntervalFromExternal(ext_reader);
  EXPECT_EQ(interval.interval_size(), 4u);

  MemoryWriter ext_writer(ext);
  LimitedStreamWriter limited = MakeLimitedWriterFromExternal(ext_writer);
  PW_TEST_EXPECT_OK(limited.Write(std::byte{7}));
}

#if PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if PW_NC_TEST(ReturnDanglingMemoryWriterBufferWrittenData)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] ConstByteSpan ReturnDanglingMemoryWriterBufferWrittenData() {
  MemoryWriterBuffer<16> writer;
  return writer.WrittenData();
}
#elif PW_NC_TEST(ReturnDanglingMemoryWriterBufferData)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] std::byte* ReturnDanglingMemoryWriterBufferData() {
  MemoryWriterBuffer<16> writer;
  return writer.data();
}
#elif PW_NC_TEST(ReturnDanglingMemoryWriterBufferConstData)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const std::byte* ReturnDanglingMemoryWriterBufferConstData() {
  const MemoryWriterBuffer<16> writer;
  return writer.data();
}
#elif PW_NC_TEST(ReturnDanglingMemoryWriterBufferBegin)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const std::byte* ReturnDanglingMemoryWriterBufferBegin() {
  MemoryWriterBuffer<16> writer;
  return writer.begin();
}
#elif PW_NC_TEST(ReturnDanglingMemoryWriterBufferEnd)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const std::byte* ReturnDanglingMemoryWriterBufferEnd() {
  MemoryWriterBuffer<16> writer;
  return writer.end();
}
#elif PW_NC_TEST(ReturnDanglingMemoryWriterBufferSubscript)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const std::byte& ReturnDanglingMemoryWriterBufferSubscript() {
  MemoryWriterBuffer<16> writer;
  return writer[0];
}
#elif PW_NC_TEST(ReturnDanglingMemoryWriterLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] MemoryWriter ReturnDanglingMemoryWriterLocalBuffer() {
  std::array<std::byte, 16> local_buf{};
  return MemoryWriter(local_buf);
}
#elif PW_NC_TEST(ReturnDanglingMemoryReaderLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] MemoryReader ReturnDanglingMemoryReaderLocalBuffer() {
  std::array<std::byte, 16> local_buf{};
  return MemoryReader(local_buf);
}
#elif PW_NC_TEST(ReturnDanglingIntervalReaderReset)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] IntervalReader& ReturnDanglingIntervalReaderReset(
    SeekableReader& ext_reader) {
  IntervalReader reader(ext_reader, 0, 4);
  return reader.Reset();
}
#elif PW_NC_TEST(ReturnDanglingIntervalReaderExhaust)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] IntervalReader& ReturnDanglingIntervalReaderExhaust(
    SeekableReader& ext_reader) {
  IntervalReader reader(ext_reader, 0, 4);
  return reader.Exhaust();
}
#elif PW_NC_TEST(ReturnDanglingIntervalReaderLocalReader)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] IntervalReader ReturnDanglingIntervalReaderLocalReader(
    ConstByteSpan ext) {
  MemoryReader local_reader(ext);
  return IntervalReader(local_reader, 0, 4);
}
#elif PW_NC_TEST(ReturnDanglingIntervalReaderViewLocalReader)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] IntervalReader::View
ReturnDanglingIntervalReaderViewLocalReader(ConstByteSpan ext) {
  MemoryReader local_reader(ext);
  return IntervalReader::View(local_reader, 0, 4);
}
#elif PW_NC_TEST(ReturnDanglingLimitedStreamWriterLocalWriter)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] LimitedStreamWriter
ReturnDanglingLimitedStreamWriterLocalWriter(ByteSpan ext) {
  MemoryWriter local_writer(ext);
  return LimitedStreamWriter(local_writer);
}
#endif  // PW_NC_TEST

#endif  // PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if _PW_HAS_LIFETIME_SAFETY
PW_MODIFY_DIAGNOSTICS_POP();
#endif

}  // namespace
