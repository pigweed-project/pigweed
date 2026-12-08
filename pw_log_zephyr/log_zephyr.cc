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

#include "pw_log_zephyr/log_zephyr.h"

#include <stdarg.h>
#include <stdint.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_core.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/sys/util.h>

#if IS_ENABLED(CONFIG_LOG) && !IS_ENABLED(CONFIG_LOG_MODE_MINIMAL)
#include <zephyr/logging/log_msg.h>
#elif !IS_ENABLED(CONFIG_LOG) && IS_ENABLED(CONFIG_PRINTK)
#include <zephyr/sys/printk.h>
#endif

#include "pw_log/levels.h"
#include "pw_log_zephyr/config.h"

// Register the Zephyr logging module once in this translation unit rather than
// declaring it in log_zephyr.h, so consumers with their own LOG_MODULE_REGISTER
// or LOG_LEVEL definitions do not collide with Pigweed's header.
LOG_MODULE_REGISTER(PW_LOG_ZEPHYR_MODULE_NAME, PW_LOG_ZEPHYR_LOG_LEVEL);

namespace pw::log_zephyr {
namespace {

#if IS_ENABLED(CONFIG_LOG) || IS_ENABLED(CONFIG_PRINTK)
uint32_t PigweedLevelToZephyrLevel(int level) {
  switch (level) {
    case PW_LOG_LEVEL_INFO:
      return LOG_LEVEL_INF;
    case PW_LOG_LEVEL_WARN:
      return LOG_LEVEL_WRN;
    case PW_LOG_LEVEL_ERROR:
    case PW_LOG_LEVEL_CRITICAL:
    case PW_LOG_LEVEL_FATAL:
      return LOG_LEVEL_ERR;
    case PW_LOG_LEVEL_DEBUG:
    default:
      return LOG_LEVEL_DBG;
  }
}
#endif

}  // namespace
}  // namespace pw::log_zephyr

extern "C" void pw_log_zephyr_HandleLog(int level, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  pw_log_zephyr_HandleLogVaList(level, fmt, args);
  va_end(args);
}

extern "C" void pw_log_zephyr_HandleLogVaList(int level,
                                              const char* fmt,
                                              va_list args) {
#if IS_ENABLED(CONFIG_LOG)
  if (fmt != nullptr) {
    const uint32_t zlevel = pw::log_zephyr::PigweedLevelToZephyrLevel(level);
    do {
      Z_LOG_LEVEL_ALL_CHECK_BREAK(zlevel, 0, Z_LOG_CURRENT_DATA());
#if IS_ENABLED(CONFIG_LOG_MODE_MINIMAL)
      Z_LOG_TO_VPRINTK(static_cast<int>(zlevel), fmt, args);
#else
      z_log_msg_runtime_vcreate(Z_LOG_LOCAL_DOMAIN_ID,
                                Z_LOG_CURRENT_DATA(),
                                static_cast<uint8_t>(zlevel),
                                /*data=*/nullptr,
                                /*dlen=*/0,
                                Z_LOG_MSG_CBPRINTF_FLAGS(0),
                                fmt,
                                args);
#endif
    } while (false);
  }
#elif IS_ENABLED(CONFIG_PRINTK)
  if (fmt != nullptr) {
    const uint32_t zlevel = pw::log_zephyr::PigweedLevelToZephyrLevel(level);
    if (zlevel <= static_cast<uint32_t>(PW_LOG_ZEPHYR_LOG_LEVEL)) {
      printk("%c: ", z_log_minimal_level_to_char(static_cast<int>(zlevel)));
      vprintk(fmt, args);
      printk("\n");
    }
  }
#else
  static_cast<void>(fmt);
  static_cast<void>(args);
#endif

  if (level == PW_LOG_LEVEL_FATAL) {
    LOG_PANIC();
    k_panic();
  }
}
