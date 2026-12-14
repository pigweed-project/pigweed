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

#pragma once

#include <lib/inspect/cpp/inspect.h>

#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace bthost {

class BuildInfo final {
 public:
  static constexpr const char* kDefaultPath = "/pkg/data/build_info.txt";

  // Maximum number of local commit strings recorded in the Inspect StringArray.
  // This bounds Inspect VMO usage and startup log volume.
  static constexpr size_t kMaxInspectLocalCommits = 64;

  BuildInfo() = default;

  // Reads and parses build provenance from |path| (defaults to
  // /pkg/data/build_info.txt). Returns default "unknown" fields with
  // `loaded() == false` if the file cannot be read.
  static BuildInfo Read(const char* path = kDefaultPath);

  // Reads and parses build provenance from an open |file| stream.
  static BuildInfo Read(std::FILE* file, std::string_view source_path);

  // Parses key=value lines from a build_info.txt payload.
  static BuildInfo Parse(std::string_view contents);

  // Logs build provenance at INFO (or WARN if unavailable), with one line per
  // recorded commit that was not in the upstream branch as of the build (and a
  // summary line if older commits were truncated). Which commits count as
  // "not upstream" depends on how upstream was resolved at build time; a
  // stale upstream ref can include commits that have since merged.
  void Log() const;

  // Records build provenance as a child node (`build_info` by default) on
  // |parent| whose lifetime is tied to |parent|.
  void AttachInspect(inspect::Node& parent,
                     std::string_view node_name = "build_info") const;

  bool loaded() const { return loaded_; }
  const std::string& commit() const { return commit_; }
  bool dirty() const { return dirty_; }
  const std::string& branch() const { return branch_; }
  const std::string& upstream() const { return upstream_; }
  const std::string& merge_base() const { return merge_base_; }
  const std::string& fuchsia_sdk_version() const {
    return fuchsia_sdk_version_;
  }
  const std::string& fuchsia_api_level() const { return fuchsia_api_level_; }
  const std::string& build_timestamp() const { return build_timestamp_; }
  size_t local_commit_count() const { return local_commit_count_; }
  const std::vector<std::string>& local_commits() const {
    return local_commits_;
  }

 private:
  bool loaded_ = false;
  std::string source_path_ = kDefaultPath;
  std::string commit_ = "unknown";
  bool dirty_ = false;
  std::string branch_ = "unknown";
  std::string upstream_ = "unknown";
  std::string merge_base_ = "unknown";
  std::string fuchsia_sdk_version_ = "unknown";
  std::string fuchsia_api_level_ = "unknown";
  std::string build_timestamp_ = "unknown";
  size_t local_commit_count_ = 0;
  std::vector<std::string> local_commits_;
};

}  // namespace bthost
