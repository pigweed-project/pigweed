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

#include "pw_bluetooth_sapphire/fuchsia/bt_host/build_info.h"

#include <lib/inspect/cpp/hierarchy.h>
#include <lib/inspect/cpp/inspect.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "pw_bluetooth_sapphire/internal/host/testing/inspect_util.h"

namespace bthost::testing {
namespace {

using ::bt::testing::GetInspectValue;
using ::bt::testing::ReadInspect;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

TEST(BuildInfoTest, ParseFullProvenanceAndEqualsInSubject) {
  constexpr std::string_view kSample =
      "# comment\n"
      "commit=8299ec8bbc04abcdef0123456789abcdef012345\n"
      "dirty=true\n"
      "branch=upf-stack\n"
      "upstream=origin/main\n"
      "merge_base=bc5b7f3b81eb3f0a7430102280ce2622bc4f3214\n"
      "fuchsia_sdk_version=33.20260911.5.1\n"
      "fuchsia_api_level=31\n"
      "build_timestamp=2026-09-15T04:30:00Z\n"
      "local_commit_count=2\n"
      "local_commit=8299ec8bbc04 pw_bluetooth_sapphire: Set flag=1 "
      "(Change-Id: I6367ee29192c1fff44d64e5e16d8d9446badb417)\n"
      "local_commit=0b31f36b0c32 Roll SDK "
      "(Reviewed-on: https://pigweed-review.googlesource.com/c/466865)\n";

  BuildInfo info = BuildInfo::Parse(kSample);
  EXPECT_TRUE(info.loaded());
  EXPECT_EQ(info.commit(), "8299ec8bbc04abcdef0123456789abcdef012345");
  EXPECT_TRUE(info.dirty());
  EXPECT_EQ(info.branch(), "upf-stack");
  EXPECT_EQ(info.upstream(), "origin/main");
  EXPECT_EQ(info.merge_base(), "bc5b7f3b81eb3f0a7430102280ce2622bc4f3214");
  EXPECT_EQ(info.fuchsia_sdk_version(), "33.20260911.5.1");
  EXPECT_EQ(info.fuchsia_api_level(), "31");
  EXPECT_EQ(info.build_timestamp(), "2026-09-15T04:30:00Z");
  EXPECT_EQ(info.local_commit_count(), 2u);
  EXPECT_THAT(
      info.local_commits(),
      ElementsAre(
          "8299ec8bbc04 pw_bluetooth_sapphire: Set flag=1 "
          "(Change-Id: I6367ee29192c1fff44d64e5e16d8d9446badb417)",
          "0b31f36b0c32 Roll SDK "
          "(Reviewed-on: https://pigweed-review.googlesource.com/c/466865)"));

  // Exercise logging on populated BuildInfo and when local commits were
  // truncated below local_commit_count.
  info.Log();

  BuildInfo truncated_info = BuildInfo::Parse(
      "commit=8299ec8bbc04abcdef0123456789abcdef012345\n"
      "local_commit_count=80\n"
      "local_commit=8299ec8bbc04 newest commit\n");
  EXPECT_EQ(truncated_info.local_commit_count(), 80u);
  EXPECT_THAT(truncated_info.local_commits(),
              ElementsAre("8299ec8bbc04 newest commit"));
  truncated_info.Log();
}

TEST(BuildInfoTest, ParseEmptyAndMissingFileFallback) {
  BuildInfo empty_info = BuildInfo::Parse("");
  EXPECT_FALSE(empty_info.loaded());
  EXPECT_EQ(empty_info.commit(), "unknown");
  EXPECT_FALSE(empty_info.dirty());
  EXPECT_EQ(empty_info.upstream(), "unknown");
  EXPECT_EQ(empty_info.local_commit_count(), 0u);
  EXPECT_THAT(empty_info.local_commits(), IsEmpty());

  BuildInfo missing_info =
      BuildInfo::Read("/pkg/data/does_not_exist_12345.txt");
  EXPECT_FALSE(missing_info.loaded());
  EXPECT_EQ(missing_info.commit(), "unknown");
  missing_info.Log();

  BuildInfo null_path_info = BuildInfo::Read(static_cast<const char*>(nullptr));
  EXPECT_FALSE(null_path_info.loaded());
  EXPECT_EQ(null_path_info.commit(), "unknown");

  BuildInfo null_stream_info =
      BuildInfo::Read(static_cast<std::FILE*>(nullptr), "null_stream.txt");
  EXPECT_FALSE(null_stream_info.loaded());
  EXPECT_EQ(null_stream_info.commit(), "unknown");

  // Reading a directory path must fall back to defaults whether fopen() fails
  // outright or succeeds and the subsequent read fails. This only checks the
  // fallback result, not which of the two paths was taken.
  BuildInfo dir_info = BuildInfo::Read("/pkg/data");
  EXPECT_FALSE(dir_info.loaded());
  EXPECT_EQ(dir_info.commit(), "unknown");

  // Unrecognized keys, empty values, and malformed values must not mark
  // BuildInfo as loaded.
  BuildInfo invalid_only = BuildInfo::Parse(
      "unknown_key=foo\n"
      "commit=   \n"
      "dirty=maybe\n"
      "local_commit=\n"
      "local_commit_count=not_a_number\n");
  EXPECT_FALSE(invalid_only.loaded());
  EXPECT_EQ(invalid_only.commit(), "unknown");
  EXPECT_FALSE(invalid_only.dirty());
  EXPECT_EQ(invalid_only.local_commit_count(), 0u);
  EXPECT_THAT(invalid_only.local_commits(), IsEmpty());

  // CRLF line endings, padded keys/values, and malformed local_commit_count
  // falling back to local_commits().size().
  BuildInfo crlf_info = BuildInfo::Parse(
      "  commit = abc123def456  \r\n"
      "  dirty = yes \r\n"
      "  local_commit_count = invalid \r\n"
      "  local_commit = abc123def456 Subject line  \r\n");
  EXPECT_TRUE(crlf_info.loaded());
  EXPECT_EQ(crlf_info.commit(), "abc123def456");
  EXPECT_TRUE(crlf_info.dirty());
  EXPECT_EQ(crlf_info.local_commit_count(), 1u);
  EXPECT_THAT(crlf_info.local_commits(),
              ElementsAre("abc123def456 Subject line"));
}

TEST(BuildInfoTest, ParseDirtyFalseSetsLoadedAndOverridesTrue) {
  constexpr std::string_view kFalseValues[] = {"false", "0", "no"};
  for (std::string_view value : kFalseValues) {
    std::string entry = "dirty=" + std::string(value) + "\n";
    BuildInfo clean = BuildInfo::Parse(entry);
    EXPECT_TRUE(clean.loaded()) << value;
    EXPECT_FALSE(clean.dirty()) << value;

    BuildInfo overridden = BuildInfo::Parse("dirty=true\n" + entry);
    EXPECT_TRUE(overridden.loaded()) << value;
    EXPECT_FALSE(overridden.dirty()) << value;
  }
}

TEST(BuildInfoTest, ParseLocalCommitCountUsesParsedLinesWhenLarger) {
  BuildInfo info = BuildInfo::Parse(
      "commit=8299ec8bbc04abcdef0123456789abcdef012345\n"
      "local_commit_count=1\n"
      "local_commit=aaa111 first\n"
      "local_commit=bbb222 second\n"
      "local_commit=ccc333 third\n");
  EXPECT_TRUE(info.loaded());
  EXPECT_EQ(info.local_commit_count(), 3u);
  EXPECT_THAT(info.local_commits(),
              ElementsAre("aaa111 first", "bbb222 second", "ccc333 third"));
}

TEST(BuildInfoTest, ParseIgnoresMissingEqualsAndEmptyKeyLines) {
  BuildInfo invalid = BuildInfo::Parse(
      "line_without_equals\n"
      "=missing_key\n"
      "   =whitespace_key\n");
  EXPECT_FALSE(invalid.loaded());
  EXPECT_EQ(invalid.commit(), "unknown");

  BuildInfo mixed = BuildInfo::Parse(
      "line_without_equals\n"
      "=missing_key\n"
      "commit=abc123\n");
  EXPECT_TRUE(mixed.loaded());
  EXPECT_EQ(mixed.commit(), "abc123");
}

TEST(BuildInfoTest, ReadTruncatesIncompleteTrailingLinePastMaxBytes) {
  constexpr size_t kMaxBytes = 64 * 1024;
  std::string payload =
      "commit=8299ec8bbc04abcdef0123456789abcdef012345\n"
      "local_commit=first_complete_entry\n";
  while (payload.size() + 64 < kMaxBytes) {
    payload += "# padding comment line to approach 64 KiB cap\n";
  }
  // Append a final entry that crosses the 64 KiB boundary mid-value.
  payload += "local_commit=";
  payload.append(kMaxBytes - payload.size() + 128, 'x');
  payload += '\n';
  ASSERT_GT(payload.size(), kMaxBytes);

  std::FILE* stream = fmemopen(payload.data(), payload.size(), "rb");
  ASSERT_NE(stream, nullptr);
  BuildInfo info = BuildInfo::Read(stream, "oversized_build_info.txt");
  std::fclose(stream);

  EXPECT_TRUE(info.loaded());
  EXPECT_EQ(info.commit(), "8299ec8bbc04abcdef0123456789abcdef012345");
  EXPECT_THAT(info.local_commits(), ElementsAre("first_complete_entry"));

  // A single >64 KiB line with no newline at all is discarded cleanly.
  std::string single_overlong_line = "commit=";
  single_overlong_line.append(kMaxBytes + 32, 'a');
  std::FILE* overlong_stream =
      fmemopen(single_overlong_line.data(), single_overlong_line.size(), "rb");
  ASSERT_NE(overlong_stream, nullptr);
  BuildInfo dropped = BuildInfo::Read(overlong_stream, "single_overlong.txt");
  std::fclose(overlong_stream);
  EXPECT_FALSE(dropped.loaded());
  EXPECT_EQ(dropped.commit(), "unknown");

  // An exact 64 KiB payload (EOF at byte 65536) preserves a trailing line
  // without a final newline.
  std::string exact_cap = "# ";
  exact_cap.append(kMaxBytes - 2 - 14, 'p');
  exact_cap += "\ncommit=abcdef";
  ASSERT_EQ(exact_cap.size(), kMaxBytes);
  std::FILE* exact_stream = fmemopen(exact_cap.data(), exact_cap.size(), "rb");
  ASSERT_NE(exact_stream, nullptr);
  BuildInfo exact_info = BuildInfo::Read(exact_stream, "exact_cap.txt");
  std::fclose(exact_stream);
  EXPECT_TRUE(exact_info.loaded());
  EXPECT_EQ(exact_info.commit(), "abcdef");

  // When byte 65536 in the stream is '\n', the complete line ending at byte
  // 65535 is preserved even if further lines follow.
  std::string newline_at_cap = exact_cap + "\nlocal_commit=dropped_after_cap\n";
  std::FILE* newline_at_cap_stream =
      fmemopen(newline_at_cap.data(), newline_at_cap.size(), "rb");
  ASSERT_NE(newline_at_cap_stream, nullptr);
  BuildInfo newline_at_cap_info =
      BuildInfo::Read(newline_at_cap_stream, "newline_at_cap.txt");
  std::fclose(newline_at_cap_stream);
  EXPECT_TRUE(newline_at_cap_info.loaded());
  EXPECT_EQ(newline_at_cap_info.commit(), "abcdef");
  EXPECT_THAT(newline_at_cap_info.local_commits(), IsEmpty());
}

TEST(BuildInfoTest, ReadReturnsFallbackOnStreamError) {
  char write_buf[16] = {};
  std::FILE* write_only = fmemopen(write_buf, sizeof(write_buf), "wb");
  ASSERT_NE(write_only, nullptr);
  ASSERT_EQ(std::ferror(write_only), 0);
  BuildInfo write_only_info = BuildInfo::Read(write_only, "write_only.txt");
  EXPECT_NE(std::ferror(write_only), 0);
  std::fclose(write_only);
  EXPECT_FALSE(write_only_info.loaded());
  EXPECT_EQ(write_only_info.commit(), "unknown");

  // Pre-set a sticky stream error on a readable buffer so Read() must discard
  // valid bytes; Fuchsia's stdio.h lacks fopencookie/funopen for mid-read I/O
  // faults.
  std::string payload = "commit=abc123\n";
  std::FILE* errored = fmemopen(payload.data(), payload.size(), "rb");
  ASSERT_NE(errored, nullptr);
  ASSERT_EQ(std::fwrite("x", 1, 1, errored), 0u);
  ASSERT_NE(std::ferror(errored), 0);
  BuildInfo errored_info = BuildInfo::Read(errored, "errored.txt");
  std::fclose(errored);
  EXPECT_FALSE(errored_info.loaded());
  EXPECT_EQ(errored_info.commit(), "unknown");
}

TEST(BuildInfoTest, AttachInspectPopulatesHierarchyAndCapsArray) {
  std::string payload =
      "commit=deadbeef0123456789abcdef0123456789abcdef\n"
      "dirty=true\n"
      "branch=test-branch\n"
      "upstream=origin/main\n"
      "merge_base=0123456789abcdef0123456789abcdef01234567\n"
      "fuchsia_sdk_version=33.20260911.5.1\n"
      "fuchsia_api_level=31\n"
      "build_timestamp=2026-11-09T23:00:00Z\n";
  for (size_t i = 0; i < BuildInfo::kMaxInspectLocalCommits + 5; ++i) {
    payload += "local_commit=commit_" + std::to_string(i) + "\n";
  }

  BuildInfo info = BuildInfo::Parse(payload);
  EXPECT_EQ(info.local_commit_count(), BuildInfo::kMaxInspectLocalCommits + 5);
  EXPECT_EQ(info.local_commits().size(), BuildInfo::kMaxInspectLocalCommits);

  inspect::Inspector inspector;
  info.AttachInspect(inspector.GetRoot());

  EXPECT_EQ(GetInspectValue<inspect::StringPropertyValue>(
                inspector, {"build_info", "commit"}),
            "deadbeef0123456789abcdef0123456789abcdef");
  EXPECT_EQ(GetInspectValue<inspect::BoolPropertyValue>(
                inspector, {"build_info", "dirty"}),
            true);
  EXPECT_EQ(GetInspectValue<inspect::StringPropertyValue>(
                inspector, {"build_info", "branch"}),
            "test-branch");
  EXPECT_EQ(GetInspectValue<inspect::StringPropertyValue>(
                inspector, {"build_info", "upstream"}),
            "origin/main");
  EXPECT_EQ(GetInspectValue<inspect::StringPropertyValue>(
                inspector, {"build_info", "merge_base"}),
            "0123456789abcdef0123456789abcdef01234567");
  EXPECT_EQ(GetInspectValue<inspect::StringPropertyValue>(
                inspector, {"build_info", "fuchsia_sdk_version"}),
            "33.20260911.5.1");
  EXPECT_EQ(GetInspectValue<inspect::StringPropertyValue>(
                inspector, {"build_info", "fuchsia_api_level"}),
            "31");
  EXPECT_EQ(GetInspectValue<inspect::StringPropertyValue>(
                inspector, {"build_info", "build_timestamp"}),
            "2026-11-09T23:00:00Z");
  EXPECT_EQ(GetInspectValue<inspect::UintPropertyValue>(
                inspector, {"build_info", "local_commit_count"}),
            static_cast<uint64_t>(BuildInfo::kMaxInspectLocalCommits + 5));

  inspect::Hierarchy hierarchy = ReadInspect(inspector);
  const inspect::Hierarchy* node = hierarchy.GetByPath({"build_info"});
  ASSERT_NE(node, nullptr);
  const auto* commits_prop =
      node->node().get_property<inspect::StringArrayValue>("local_commits");
  ASSERT_NE(commits_prop, nullptr);
  ASSERT_EQ(commits_prop->value().size(), BuildInfo::kMaxInspectLocalCommits);
  EXPECT_EQ(commits_prop->value().front(), "commit_0");
  EXPECT_EQ(commits_prop->value().back(),
            "commit_" + std::to_string(BuildInfo::kMaxInspectLocalCommits - 1));

  // When local_commits is empty, the StringArray property is omitted.
  BuildInfo no_local_commits = BuildInfo::Parse("commit=abc123\n");
  inspect::Inspector empty_inspector;
  no_local_commits.AttachInspect(empty_inspector.GetRoot());
  inspect::Hierarchy empty_hierarchy = ReadInspect(empty_inspector);
  const inspect::Hierarchy* empty_node =
      empty_hierarchy.GetByPath({"build_info"});
  ASSERT_NE(empty_node, nullptr);
  EXPECT_EQ(empty_node->node().get_property<inspect::StringArrayValue>(
                "local_commits"),
            nullptr);
}

// Git fields depend on the builder's workspace status command and
// build_timestamp depends on --stamp, while fuchsia_sdk_version and
// fuchsia_api_level are always populated for :test_pkg (checking != "unknown"
// also permits --@fuchsia_sdk//flags:fuchsia_api_level overrides like HEAD).
TEST(BuildInfoTest, PackagedResourceIsPresent) {
  BuildInfo packaged = BuildInfo::Read();
  EXPECT_TRUE(packaged.loaded());
  EXPECT_NE(packaged.fuchsia_sdk_version(), "unknown");
  EXPECT_NE(packaged.fuchsia_api_level(), "unknown");
  EXPECT_GE(packaged.local_commit_count(), packaged.local_commits().size());
}

}  // namespace
}  // namespace bthost::testing
