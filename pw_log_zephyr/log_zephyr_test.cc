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

// Include pw_log/log.h in the same translation unit as LOG_LEVEL and
// LOG_MODULE_REGISTER to verify log_zephyr.h does not collide with either.
#define PW_LOG_MODULE_NAME "TEST"
#define PW_LOG_LEVEL PW_LOG_LEVEL_DEBUG

#include <zephyr/logging/log.h>
#include <zephyr/logging/log_backend.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/logging/log_output.h>

#include <coroutine>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string_view>

#include "pw_log/log.h"
#include "pw_string/string_builder.h"
#include "pw_sync/counting_semaphore.h"
#include "pw_sync/mutex.h"
#include "pw_unit_test/framework.h"

#define LOG_LEVEL LOG_LEVEL_INF
LOG_MODULE_REGISTER(pw_log_zephyr_test_module, LOG_LEVEL);

extern "C" void pw_log_zephyr_TestPlainC(int value);

namespace pw::log_zephyr {
namespace {

constexpr size_t kCaptureBufferSize = 256;
constexpr size_t kOutputWorkBufferSize = 64;

struct CaptureState {
  pw::sync::Mutex mutex;
  pw::sync::CountingSemaphore message_sem;
  bool capturing = false;
  uint8_t last_level = 0;
  pw::StringBuffer<32> last_source;
  pw::StringBuffer<kCaptureBufferSize> last_message;
  size_t count = 0;
};

CaptureState capture;

int CaptureOutputFunc(uint8_t* data, size_t length, void* /*ctx*/) {
  capture.last_message.append(
      std::string_view(reinterpret_cast<const char*>(data), length));
  return static_cast<int>(length);
}

uint8_t output_work_buf[kOutputWorkBufferSize];
LOG_OUTPUT_DEFINE(test_log_output,
                  CaptureOutputFunc,
                  output_work_buf,
                  sizeof(output_work_buf));

void TestBackendProcess(const struct log_backend* const /*backend*/,
                        union log_msg_generic* msg) {
  if (msg->generic.type != Z_LOG_MSG_LOG) {
    return;
  }

  const int16_t source_id = log_msg_get_source_id(&msg->log);
  const char* source_name =
      source_id >= 0 ? log_source_name_get(log_msg_get_domain(&msg->log),
                                           static_cast<uint32_t>(source_id))
                     : nullptr;

  if (source_name == nullptr || std::strcmp(source_name, "pigweed") != 0) {
    return;
  }

  bool notify = false;
  {
    std::lock_guard lock(capture.mutex);
    if (capture.capturing) {
      capture.last_level = msg->log.hdr.desc.level;
      capture.last_source.clear();
      capture.last_source.append(source_name);
      capture.last_message.clear();
      log_output_msg_process(&test_log_output, &msg->log, /*flags=*/0);
      capture.count++;
      notify = true;
    }
  }
  if (notify) {
    capture.message_sem.release();
  }
}

void TestBackendInit(const struct log_backend* const /*backend*/) {}
void TestBackendPanic(const struct log_backend* const /*backend*/) {}
void TestBackendDropped(const struct log_backend* const /*backend*/,
                        uint32_t /*cnt*/) {}

const struct log_backend_api kTestBackendApi = {
    .process = TestBackendProcess,
    .dropped = TestBackendDropped,
    .panic = TestBackendPanic,
    .init = TestBackendInit,
    .is_ready = nullptr,
    .format_set = nullptr,
    .notify = nullptr,
};

LOG_BACKEND_DEFINE(pw_log_zephyr_test_backend,
                   kTestBackendApi,
                   /*autostart=*/true);

class LogZephyrTest : public ::testing::Test {
 protected:
  void SetUp() override {
    log_flush();
    while (capture.message_sem.try_acquire()) {
    }
    std::lock_guard lock(capture.mutex);
    capture.last_level = 0;
    capture.last_source.clear();
    capture.last_message.clear();
    capture.count = 0;
    capture.capturing = true;
  }

  void TearDown() override {
    log_flush();
    std::lock_guard lock(capture.mutex);
    capture.capturing = false;
  }

  void WaitForMessage() {
    log_flush();
    capture.message_sem.acquire();
  }
};

TEST_F(LogZephyrTest, RoutesLevelsToZephyr) {
  struct LevelCase {
    int pw_level;
    uint8_t expected_zephyr_level;
    const char* text;
  };
  constexpr LevelCase kCases[] = {
      {PW_LOG_LEVEL_DEBUG, LOG_LEVEL_DBG, "dbg msg"},
      {PW_LOG_LEVEL_INFO, LOG_LEVEL_INF, "inf msg"},
      {PW_LOG_LEVEL_WARN, LOG_LEVEL_WRN, "wrn msg"},
      {PW_LOG_LEVEL_ERROR, LOG_LEVEL_ERR, "err msg"},
      {PW_LOG_LEVEL_CRITICAL, LOG_LEVEL_ERR, "crt msg"},
  };

  for (const auto& tc : kCases) {
    PW_LOG(tc.pw_level, PW_LOG_LEVEL, PW_LOG_MODULE_NAME, 0, "%s", tc.text);
    WaitForMessage();

    std::lock_guard lock(capture.mutex);
    EXPECT_EQ(capture.last_level, tc.expected_zephyr_level);
    EXPECT_EQ(capture.last_source.view(), "pigweed");
    EXPECT_NE(capture.last_message.view().find("TEST "),
              std::string_view::npos);
    EXPECT_NE(capture.last_message.view().find(tc.text),
              std::string_view::npos);
  }
}

TEST_F(LogZephyrTest, CopiesTransientStackStringsInDeferredMode) {
  static_assert(IS_ENABLED(CONFIG_LOG_MODE_DEFERRED));
  char transient[] = "stack-value-123";
  PW_LOG_INFO("payload=%s", transient);
  std::memset(transient, 'X', sizeof(transient) - 1);

  WaitForMessage();

  std::lock_guard lock(capture.mutex);
  EXPECT_EQ(capture.last_level, LOG_LEVEL_INF);
  EXPECT_NE(capture.last_message.view().find("payload=stack-value-123"),
            std::string_view::npos);
}

TEST_F(LogZephyrTest, PlainCLogsThroughZephyr) {
  pw_log_zephyr_TestPlainC(42);
  WaitForMessage();

  std::lock_guard lock(capture.mutex);
  EXPECT_EQ(capture.last_level, LOG_LEVEL_INF);
  EXPECT_NE(capture.last_message.view().find("CMOD plain c 42"),
            std::string_view::npos);
}

TEST_F(LogZephyrTest, CoexistsWithZephyrLogModuleRegister) {
  LOG_INF("native zephyr log");
  PW_LOG_INFO("pigweed log alongside zephyr");
  WaitForMessage();

  std::lock_guard lock(capture.mutex);
  EXPECT_EQ(capture.count, 1u);
  EXPECT_NE(capture.last_message.view().find("pigweed log alongside zephyr"),
            std::string_view::npos);
}

struct SimpleCoro {
  struct promise_type {
    SimpleCoro get_return_object() { return {}; }
    std::suspend_never initial_suspend() noexcept { return {}; }
    std::suspend_never final_suspend() noexcept { return {}; }
    void return_void() noexcept {}
    void unhandled_exception() noexcept {}
  };
};

SimpleCoro LogInsideCoroutine(int value) {
  PW_LOG_INFO("from coroutine %d", value);
  co_return;
}

TEST_F(LogZephyrTest, CompilesAndLogsInsideCpp20Coroutine) {
  LogInsideCoroutine(7);
  WaitForMessage();

  std::lock_guard lock(capture.mutex);
  EXPECT_EQ(capture.last_level, LOG_LEVEL_INF);
  EXPECT_NE(capture.last_message.view().find("from coroutine 7"),
            std::string_view::npos);
}

TEST_F(LogZephyrTest, HandlesTrailingCommaInLogMacro) {
  PW_LOG_INFO("trailing %d %d", 1, 2, );
  WaitForMessage();

  std::lock_guard lock(capture.mutex);
  EXPECT_EQ(capture.last_level, LOG_LEVEL_INF);
  EXPECT_NE(capture.last_message.view().find("trailing 1 2"),
            std::string_view::npos);
}

}  // namespace
}  // namespace pw::log_zephyr
