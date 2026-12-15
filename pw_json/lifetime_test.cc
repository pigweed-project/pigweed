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
#include <string_view>

#include "pw_compilation_testing/negative_compilation.h"
#include "pw_json/builder.h"
#include "pw_preprocessor/compiler.h"
#include "pw_span/span.h"
#include "pw_unit_test/framework.h"

namespace {

using pw::JsonArray;
using pw::JsonBuffer;
using pw::JsonBuilder;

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
const char* GetDataFromExternal(pw::span<char> ext) {
  return JsonBuilder(ext).data();
}

TEST(JsonLifetimeTest, ValidJsonBuilderAndNestingPatterns) {
  std::array<char, 64> ext{};
  JsonBuilder builder(ext);
  builder.StartObject().Add("a", 1);
  EXPECT_EQ(std::string_view(GetDataFromExternal(ext)), "null");

  JsonBuffer<64> buffer;
  JsonArray& arr1 = buffer.StartArray();
  auto arr2 = arr1.AppendNestedObject().Add("a", 1).AddNestedArray("b");
  arr2.Append(0);
  EXPECT_EQ(std::string_view(buffer), R"([{"a": 1, "b": [0]}])");
}

#if PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if PW_NC_TEST(ReturnDanglingJsonBufferData)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const char* ReturnDanglingJsonBufferData() {
  JsonBuffer<32> jb;
  return jb.data();
}
#elif PW_NC_TEST(ReturnDanglingJsonBufferImplicitStringView)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] std::string_view ReturnDanglingJsonBufferImplicitStringView() {
  JsonBuffer<32> jb;
  return jb;
}
#elif PW_NC_TEST(ReturnDanglingJsonBufferStartValue)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::JsonValue& ReturnDanglingJsonBufferStartValue() {
  JsonBuffer<32> jb;
  return jb.StartValue();
}
#elif PW_NC_TEST(ReturnDanglingJsonBufferStartArray)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] JsonArray& ReturnDanglingJsonBufferStartArray() {
  JsonBuffer<32> jb;
  return jb.StartArray();
}
#elif PW_NC_TEST(ReturnDanglingJsonBufferStartObject)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::JsonObject& ReturnDanglingJsonBufferStartObject() {
  JsonBuffer<32> jb;
  return jb.StartObject();
}
#elif PW_NC_TEST(ReturnDanglingJsonBuilderStartValue)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::JsonValue& ReturnDanglingJsonBuilderStartValue(
    pw::span<char> ext) {
  JsonBuilder jb(ext);
  return jb.StartValue();
}
#elif PW_NC_TEST(ReturnDanglingJsonBuilderStartArray)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] JsonArray& ReturnDanglingJsonBuilderStartArray(
    pw::span<char> ext) {
  JsonBuilder jb(ext);
  return jb.StartArray();
}
#elif PW_NC_TEST(ReturnDanglingJsonBuilderStartObject)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::JsonObject& ReturnDanglingJsonBuilderStartObject(
    pw::span<char> ext) {
  JsonBuilder jb(ext);
  return jb.StartObject();
}
#elif PW_NC_TEST(ReturnDanglingJsonArrayAppend)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] JsonArray& ReturnDanglingJsonArrayAppend(pw::span<char> ext) {
  JsonBuilder jb(ext);
  JsonArray& arr = jb.StartArray();
  return arr.Append(1);
}
#elif PW_NC_TEST(ReturnDanglingJsonArrayExtend)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] JsonArray& ReturnDanglingJsonArrayExtend(pw::span<char> ext) {
  JsonBuilder jb(ext);
  JsonArray& arr = jb.StartArray();
  return arr.Extend({1, 2});
}
#elif PW_NC_TEST(ReturnDanglingJsonArrayAppendNestedArray)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::NestedJsonArray
ReturnDanglingJsonArrayAppendNestedArray() {
  JsonBuffer<32> jb;
  return jb.StartArray().AppendNestedArray();
}
#elif PW_NC_TEST(ReturnDanglingJsonArrayAppendNestedObject)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::NestedJsonObject
ReturnDanglingJsonArrayAppendNestedObject() {
  JsonBuffer<32> jb;
  return jb.StartArray().AppendNestedObject();
}
#elif PW_NC_TEST(ReturnDanglingJsonObjectAdd)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::JsonObject& ReturnDanglingJsonObjectAdd(
    pw::span<char> ext) {
  JsonBuilder jb(ext);
  pw::JsonObject& obj = jb.StartObject();
  return obj.Add("k", 1);
}
#elif PW_NC_TEST(ReturnDanglingJsonObjectAddNestedArray)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::NestedJsonArray ReturnDanglingJsonObjectAddNestedArray() {
  JsonBuffer<32> jb;
  return jb.StartObject().AddNestedArray("k");
}
#elif PW_NC_TEST(ReturnDanglingJsonObjectAddNestedObject)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::NestedJsonObject
ReturnDanglingJsonObjectAddNestedObject() {
  JsonBuffer<32> jb;
  return jb.StartObject().AddNestedObject("k");
}
#elif PW_NC_TEST(ReturnDanglingJsonBuilderLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] JsonBuilder ReturnDanglingJsonBuilderLocalBuffer() {
  std::array<char, 32> buf{};
  return JsonBuilder(buf);
}
#endif  // PW_NC_TEST

#endif  // PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if _PW_HAS_LIFETIME_SAFETY
PW_MODIFY_DIAGNOSTICS_POP();
#endif

}  // namespace
