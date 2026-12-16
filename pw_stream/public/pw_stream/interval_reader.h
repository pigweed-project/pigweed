// Copyright 2021 The Pigweed Authors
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
//
// The header provides a set of helper utils for protobuf related operations.
// The APIs may not be finalized yet.

#pragma once

#include <cstddef>
#include <string_view>

#include "pw_assert/assert.h"
#include "pw_preprocessor/compiler.h"
#include "pw_status/status.h"
#include "pw_stream/stream.h"

namespace pw::stream {

/// @submodule{pw_stream,concrete}

// A reader wrapper that reads from a sub-interval of a given seekable
// source reader. The IntervalReader tracks and maintains its own read offset.
// It seeks the source reader to its current read offset before reading. In
// this way, multiple IntervalReaders can share the same source reader without
// interfering with each other.
class PW_ATTRIBUTE_VIEW IntervalReader : public SeekableReader {
 public:
  // A non-polymorphic, cursorless descriptor of a byte interval within a
  // SeekableReader. Unlike IntervalReader, View does not inherit from Stream
  // (avoiding a vptr and virtual destructor) until Open() constructs an
  // IntervalReader on demand.
  struct PW_ATTRIBUTE_VIEW View {
    constexpr View() = default;

    constexpr explicit View(Status err) : status(err) { PW_ASSERT(!err.ok()); }

    constexpr View(SeekableReader& reader PW_ATTRIBUTE_LIFETIME_BOUND,
                   size_t low,
                   size_t high)
        : source_reader(&reader), start(low), end(high), status(OkStatus()) {}

    IntervalReader Open() const;

    constexpr bool ok() const { return status.ok(); }

    constexpr bool operator==(const View& other) const {
      return source_reader == other.source_reader && start == other.start &&
             end == other.end && status == other.status;
    }
    constexpr bool operator!=(const View& other) const {
      return !(*this == other);
    }

    SeekableReader* source_reader = nullptr;
    size_t start = 0;
    size_t end = 0;
    Status status = Status::Unavailable();
  };

  constexpr IntervalReader() = default;

  // Create an IntervalReader with an error status.
  constexpr IntervalReader(Status status) : view_(status) {}

  // source_reader -- The source reader to read from.
  // start -- starting offset to read in `source_reader`
  // end -- ending offset in `source_reader`.
  constexpr IntervalReader(SeekableReader& source_reader
                           PW_ATTRIBUTE_LIFETIME_BOUND,
                           size_t start,
                           size_t end)
      : view_(source_reader, start, end), current_(start) {}

  constexpr View view() const { return view_; }

  // Reset the read offset to the start of the interval
  IntervalReader& Reset() PW_ATTRIBUTE_LIFETIME_BOUND {
    current_ = view_.start;
    return *this;
  }

  // Move the read offset to the end of the interval;
  IntervalReader& Exhaust() PW_ATTRIBUTE_LIFETIME_BOUND {
    current_ = view_.end;
    return *this;
  }

  // Get a reference to the source reader.
  SeekableReader& source_reader() { return *view_.source_reader; }
  size_t start() const { return view_.start; }
  size_t end() const { return view_.end; }
  size_t current() const { return current_; }
  size_t interval_size() const { return view_.end - view_.start; }
  bool ok() const { return view_.ok(); }
  Status status() const { return view_.status; }

  // For iterator comparison in Message.
  bool operator==(const IntervalReader& other) const {
    return view_.source_reader == other.view_.source_reader &&
           view_.start == other.view_.start && view_.end == other.view_.end &&
           current_ == other.current_;
  }

 private:
  StatusWithSize DoRead(ByteSpan destination) final;
  Status DoSeek(ptrdiff_t offset, Whence origin) final;
  size_t DoTell() final { return current_ - view_.start; }
  size_t ConservativeLimit(LimitType limit) const override {
    if (limit == LimitType::kRead) {
      return view_.end - current_;
    }
    return 0;
  }

  View view_;
  size_t current_ = 0;
};

inline IntervalReader IntervalReader::View::Open() const {
  return status.ok() ? IntervalReader(*source_reader, start, end)
                     : IntervalReader(status);
}

/// @}

}  // namespace pw::stream
