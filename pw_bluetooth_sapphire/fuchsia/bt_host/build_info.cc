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

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <utility>

#include "pw_bluetooth_sapphire/internal/host/common/log.h"

namespace bthost {
namespace {

constexpr size_t kMaxBuildInfoFileBytes = 64 * 1024;

std::string_view TrimAsciiWhitespace(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t' ||
                           text.front() == '\r' || text.front() == '\n')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' ||
                           text.back() == '\r' || text.back() == '\n')) {
    text.remove_suffix(1);
  }
  return text;
}

}  // namespace

// static
BuildInfo BuildInfo::Parse(std::string_view contents) {
  BuildInfo info;
  size_t explicit_commit_count = 0;
  bool has_explicit_commit_count = false;
  size_t parsed_commit_lines = 0;

  while (!contents.empty()) {
    size_t newline_pos = contents.find('\n');
    std::string_view line = (newline_pos == std::string_view::npos)
                                ? contents
                                : contents.substr(0, newline_pos);
    if (newline_pos == std::string_view::npos) {
      contents = std::string_view{};
    } else {
      contents.remove_prefix(newline_pos + 1);
    }

    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }

    std::string_view trimmed_line = TrimAsciiWhitespace(line);
    if (trimmed_line.empty() || trimmed_line.front() == '#') {
      continue;
    }

    size_t eq_pos = line.find('=');
    if (eq_pos == std::string_view::npos) {
      continue;
    }

    std::string_view key = TrimAsciiWhitespace(line.substr(0, eq_pos));
    std::string_view value = TrimAsciiWhitespace(line.substr(eq_pos + 1));
    if (key.empty() || value.empty()) {
      continue;
    }

    if (key == "commit") {
      info.commit_ = std::string(value);
      info.loaded_ = true;
    } else if (key == "dirty") {
      if (value == "true" || value == "1" || value == "yes") {
        info.dirty_ = true;
        info.loaded_ = true;
      } else if (value == "false" || value == "0" || value == "no") {
        info.dirty_ = false;
        info.loaded_ = true;
      }
    } else if (key == "branch") {
      info.branch_ = std::string(value);
      info.loaded_ = true;
    } else if (key == "upstream") {
      info.upstream_ = std::string(value);
      info.loaded_ = true;
    } else if (key == "merge_base") {
      info.merge_base_ = std::string(value);
      info.loaded_ = true;
    } else if (key == "fuchsia_sdk_version") {
      info.fuchsia_sdk_version_ = std::string(value);
      info.loaded_ = true;
    } else if (key == "fuchsia_api_level") {
      info.fuchsia_api_level_ = std::string(value);
      info.loaded_ = true;
    } else if (key == "build_timestamp") {
      info.build_timestamp_ = std::string(value);
      info.loaded_ = true;
    } else if (key == "local_commit_count") {
      size_t parsed = 0;
      auto [ptr, ec] =
          std::from_chars(value.data(), value.data() + value.size(), parsed);
      if (ec == std::errc() && ptr == value.data() + value.size()) {
        explicit_commit_count = parsed;
        has_explicit_commit_count = true;
        info.loaded_ = true;
      }
    } else if (key == "local_commit") {
      ++parsed_commit_lines;
      if (info.local_commits_.size() < kMaxInspectLocalCommits) {
        info.local_commits_.emplace_back(value);
      }
      info.loaded_ = true;
    }
  }

  if (has_explicit_commit_count) {
    info.local_commit_count_ =
        std::max(explicit_commit_count, parsed_commit_lines);
  } else {
    info.local_commit_count_ = parsed_commit_lines;
  }

  return info;
}

// static
BuildInfo BuildInfo::Read(std::FILE* file, std::string_view source_path) {
  BuildInfo fallback;
  fallback.source_path_ = std::string(source_path);
  if (file == nullptr) {
    return fallback;
  }

  std::string contents;
  std::array<char, 1024> chunk{};
  while (contents.size() < kMaxBuildInfoFileBytes) {
    size_t to_read =
        std::min(chunk.size(), kMaxBuildInfoFileBytes - contents.size());
    size_t bytes_read = std::fread(chunk.data(), 1, to_read, file);
    if (bytes_read == 0) {
      break;
    }
    contents.append(chunk.data(), bytes_read);
  }
  const int next_ch =
      (contents.size() == kMaxBuildInfoFileBytes) ? std::fgetc(file) : EOF;
  if (std::ferror(file) != 0) {
    return fallback;
  }
  if (next_ch != EOF && next_ch != '\n' && !contents.empty() &&
      contents.back() != '\n') {
    size_t last_newline = contents.rfind('\n');
    if (last_newline == std::string::npos) {
      contents.clear();
    } else {
      contents.erase(last_newline + 1);
    }
  }

  BuildInfo info = Parse(contents);
  info.source_path_ = std::string(source_path);
  return info;
}

// static
BuildInfo BuildInfo::Read(const char* path) {
  if (path == nullptr) {
    BuildInfo fallback;
    fallback.source_path_ = "<null>";
    return fallback;
  }

  std::FILE* file = std::fopen(path, "rb");
  if (file == nullptr) {
    BuildInfo fallback;
    fallback.source_path_ = path;
    return fallback;
  }

  BuildInfo info = Read(file, path);
  std::fclose(file);
  return info;
}

void BuildInfo::Log() const {
  if (!loaded_) {
    bt_log(WARN,
           "bt-host",
           "Pigweed build provenance unavailable (%s missing or empty)",
           source_path_.c_str());
    return;
  }

  bt_log(INFO,
         "bt-host",
         "Pigweed build info: commit=%s dirty=%s branch=%s upstream=%s "
         "merge_base=%s local_commits=%zu fuchsia_sdk=%s api_level=%s "
         "built_at=%s",
         commit_.c_str(),
         dirty_ ? "true" : "false",
         branch_.c_str(),
         upstream_.c_str(),
         merge_base_.c_str(),
         local_commit_count_,
         fuchsia_sdk_version_.c_str(),
         fuchsia_api_level_.c_str(),
         build_timestamp_.c_str());

  for (size_t i = 0; i < local_commits_.size(); ++i) {
    bt_log(INFO,
           "bt-host",
           "Pigweed commit not in %s at build [%zu/%zu]: %s",
           upstream_.c_str(),
           i + 1,
           local_commit_count_,
           local_commits_[i].c_str());
  }
  if (local_commit_count_ > local_commits_.size()) {
    bt_log(INFO,
           "bt-host",
           "Pigweed local commits truncated: %zu older commits omitted",
           local_commit_count_ - local_commits_.size());
  }
}

void BuildInfo::AttachInspect(inspect::Node& parent,
                              std::string_view node_name) const {
  parent.RecordChild(node_name, [this](inspect::Node& node) {
    node.RecordString("commit", commit_);
    node.RecordBool("dirty", dirty_);
    node.RecordString("branch", branch_);
    node.RecordString("upstream", upstream_);
    node.RecordString("merge_base", merge_base_);
    node.RecordString("fuchsia_sdk_version", fuchsia_sdk_version_);
    node.RecordString("fuchsia_api_level", fuchsia_api_level_);
    node.RecordString("build_timestamp", build_timestamp_);
    node.RecordUint("local_commit_count",
                    static_cast<uint64_t>(local_commit_count_));

    const size_t num_slots =
        std::min(local_commits_.size(), kMaxInspectLocalCommits);
    if (num_slots > 0) {
      inspect::StringArray commits_array =
          node.CreateStringArray("local_commits", num_slots);
      for (size_t i = 0; i < num_slots; ++i) {
        commits_array.Set(i, local_commits_[i]);
      }
      node.Record(std::move(commits_array));
    }
  });
}

}  // namespace bthost
