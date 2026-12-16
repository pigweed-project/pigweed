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
#include "pw_preprocessor/compiler.h"
#include "pw_protobuf/buffer_encoder.h"
#include "pw_protobuf/decoder.h"
#include "pw_protobuf/encoder.h"
#include "pw_protobuf/stream_decoder.h"
#include "pw_status/status.h"
#include "pw_stream/memory_stream.h"
#include "pw_unit_test/framework.h"

namespace {

using pw::ByteSpan;
using pw::ConstByteSpan;
using pw::protobuf::BufferEncoder;
using pw::protobuf::MemoryEncoder;
using pw::protobuf::StreamDecoder;
using pw::protobuf::StreamEncoder;
using pw::stream::MemoryReader;

class TestOverlayEncoder : public StreamEncoder {};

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
ConstByteSpan EncodeBufferConstSpanFromExternal(ByteSpan ext) {
  return BufferEncoder(ext);
}

ByteSpan EncodeBufferFromExternal(ByteSpan ext) {
  return BufferEncoder(ext).buffer();
}

TestOverlayEncoder& CastEncoderRef(StreamEncoder& encoder) {
  return pw::protobuf::StreamEncoderCast<TestOverlayEncoder>(encoder);
}

TEST(ProtobufLifetimeTest, ValidProtobufPatterns) {
  std::array<std::byte, 64> ext{};
  EXPECT_EQ(EncodeBufferConstSpanFromExternal(ext).size(), 0u);
  EXPECT_EQ(EncodeBufferFromExternal(ext).data(), ext.data());

  MemoryEncoder mem_encoder(ext);
  {
    StreamEncoder nested = mem_encoder.GetNestedEncoder(1);
    PW_TEST_EXPECT_OK(nested.WriteUint32(1, 42));
  }
  TestOverlayEncoder& overlaid = CastEncoderRef(mem_encoder);
  PW_TEST_EXPECT_OK(overlaid.WriteUint32(2, 99));
  PW_TEST_ASSERT_OK(mem_encoder.status());

  MemoryReader reader(ConstByteSpan(mem_encoder.data(), mem_encoder.size()));
  StreamDecoder decoder(reader);
  PW_TEST_ASSERT_OK(decoder.Next());
  {
    StreamDecoder nested = decoder.GetNestedDecoder();
    PW_TEST_ASSERT_OK(nested.Next());
    EXPECT_EQ(nested.ReadUint32().value(), 42u);
  }

  // Also test scoped GetBytesReader() on a bytes field.
  std::array<std::byte, 32> bytes_proto{};
  MemoryEncoder bytes_encoder(bytes_proto);
  const std::array<std::byte, 3> payload = {
      std::byte{1}, std::byte{2}, std::byte{3}};
  PW_TEST_ASSERT_OK(bytes_encoder.WriteBytes(1, payload));
  MemoryReader bytes_reader_src(
      ConstByteSpan(bytes_encoder.data(), bytes_encoder.size()));
  StreamDecoder bytes_decoder(bytes_reader_src);
  PW_TEST_ASSERT_OK(bytes_decoder.Next());
  {
    StreamDecoder::BytesReader field_reader = bytes_decoder.GetBytesReader();
    std::array<std::byte, 3> out{};
    PW_TEST_EXPECT_OK(field_reader.Read(out));
  }
}

#if PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if PW_NC_TEST(ReturnDanglingBufferEncoderView)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::protobuf::BufferEncoderView
ReturnDanglingBufferEncoderView(ByteSpan ext) {
  BufferEncoder encoder(ext);
  return encoder.view();
}
#elif PW_NC_TEST(ReturnDanglingBufferEncoderLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] BufferEncoder ReturnDanglingBufferEncoderLocalBuffer() {
  std::array<std::byte, 64> local_buf{};
  return BufferEncoder(local_buf);
}
#elif PW_NC_TEST(ReturnDanglingBufferEncoderViewLocalArgs)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::protobuf::BufferEncoderView
ReturnDanglingBufferEncoderViewLocalArgs() {
  std::array<std::byte, 64> local_buf{};
  size_t offset = 0;
  pw::Status status = pw::OkStatus();
  return pw::protobuf::BufferEncoderView(local_buf, offset, status);
}
#elif PW_NC_TEST(ReturnDanglingStreamEncoderGetNestedEncoder)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] StreamEncoder ReturnDanglingStreamEncoderGetNestedEncoder(
    ByteSpan ext) {
  MemoryEncoder encoder(ext);
  return encoder.GetNestedEncoder(1);
}
#elif PW_NC_TEST(ReturnDanglingStreamEncoderCastLocalEncoder)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] TestOverlayEncoder&
ReturnDanglingStreamEncoderCastLocalEncoder(ByteSpan ext) {
  MemoryEncoder local_encoder(ext);
  return pw::protobuf::StreamEncoderCast<TestOverlayEncoder>(local_encoder);
}
#elif PW_NC_TEST(ReturnDanglingMemoryEncoderLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] MemoryEncoder ReturnDanglingMemoryEncoderLocalBuffer() {
  std::array<std::byte, 64> local_buf{};
  return MemoryEncoder(local_buf);
}
#elif PW_NC_TEST(ReturnDanglingStreamDecoderGetBytesReader)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] StreamDecoder::BytesReader
ReturnDanglingStreamDecoderGetBytesReader(ConstByteSpan ext) {
  MemoryReader reader(ext);
  StreamDecoder decoder(reader);
  return decoder.GetBytesReader();
}
#elif PW_NC_TEST(ReturnDanglingStreamDecoderGetNestedDecoder)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] StreamDecoder ReturnDanglingStreamDecoderGetNestedDecoder(
    ConstByteSpan ext) {
  MemoryReader reader(ext);
  StreamDecoder decoder(reader);
  return decoder.GetNestedDecoder();
}
#elif PW_NC_TEST(ReturnDanglingStreamDecoderLocalReader)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] StreamDecoder ReturnDanglingStreamDecoderLocalReader(
    ConstByteSpan ext) {
  MemoryReader local_reader(ext);
  return StreamDecoder(local_reader);
}
#elif PW_NC_TEST(ReturnDanglingDecoderLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::protobuf::Decoder ReturnDanglingDecoderLocalBuffer() {
  std::array<std::byte, 16> local_buf{};
  return pw::protobuf::Decoder(local_buf);
}
#endif  // PW_NC_TEST

#endif  // PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if _PW_HAS_LIFETIME_SAFETY
PW_MODIFY_DIAGNOSTICS_POP();
#endif

}  // namespace
