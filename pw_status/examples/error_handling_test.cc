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

#include <cstdarg>
#include <cstdint>

#include "error_handling/i2c_status.h"
#include "pw_enum/traits.h"
#include "pw_log/log.h"
#include "pw_log/status.h"
#include "pw_log/tokenized_args.h"
#include "pw_preprocessor/compiler.h"
#include "pw_result/result.h"
#include "pw_status/examples/sensor_status.h"
#include "pw_status/message.h"
#include "pw_status/status.h"
#include "pw_status/try.h"
#include "pw_string/format.h"
#include "pw_string/string.h"
#include "pw_tokenizer/hash.h"
#include "pw_unit_test/framework.h"

namespace sensor_demo {
namespace {

constexpr int kCalibrationSectors = 4;

// Simulated low-level hardware responses for tests.
struct FakeBus {
  bool ack = true;
  bool timed_out = false;
  uint16_t raw_value = 2500;
  bool crc_valid = true;
};

// DOCSTAG: [error-handling-status-messages]
pw::Result<int32_t> ReadCalibrationOffset(int sector, bool crc_valid) {
  if (sector < 0 || sector >= kCalibrationSectors) {
    return pw::Status::InvalidArgument(
        PW_STATUS_MSG("Calibration sector out of range"));
  }
  if (!crc_valid) {
    return pw::Status::DataLoss(PW_STATUS_MSG("Calibration CRC mismatch"));
  }
  return -150;  // -0.150 C offset in milli-degrees
}

pw::Status LoadCalibration(int sector, bool crc_valid, int32_t& out_offset) {
  PW_TRY_ASSIGN(out_offset, ReadCalibrationOffset(sector, crc_valid));
  return pw::OkStatus();
}

void LogCalibrationLoad(int sector, bool crc_valid) {
  int32_t offset = 0;
  if (pw::Status status = LoadCalibration(sector, crc_valid, offset);
      !status.ok()) {
    // Logs "Calibration failed: DATA_LOSS (Calibration CRC mismatch)"
    // (or "Calibration failed: DATA_LOSS" when status messages are disabled).
    PW_LOG_ERROR("Calibration failed: " PW_STATUS_FMT, PW_LOG_STATUS(status));
  }
}
// DOCSTAG: [error-handling-status-messages]

// DOCSTAG: [error-handling-i2c-layer]
pw::Result<uint16_t, I2cStatus> ReadI2cRegister(const FakeBus& bus,
                                                uint8_t reg) {
  if (bus.timed_out) {
    return I2cStatus::Timeout(PW_STATUS_MSG("Clock stretch timeout"));
  }
  if (!bus.ack) {
    return I2cStatus::Nack(PW_STATUS_MSG("No ACK from sensor"));
  }
  static_cast<void>(reg);
  return bus.raw_value;
}
// DOCSTAG: [error-handling-i2c-layer]

// DOCSTAG: [error-handling-sensor-layer]
pw::Result<int32_t, SensorStatus> ReadTemperatureMilliC(
    const FakeBus& bus, int32_t calibration_offset_mc) {
  pw::Result<uint16_t, I2cStatus> raw = ReadI2cRegister(bus, /*reg=*/0x00);
  if (!raw.ok()) {
    // Log the lower-layer status (with its message) at the boundary, then
    // translate explicitly into the sensor domain's status type.
    PW_LOG_WARN("I2C register read failed: " SENSOR_DEMO_I2C_STATUS_FMT,
                PW_LOG_STATUS(raw));
    return SensorStatus::BusError(PW_STATUS_MSG("Sensor register read failed"));
  }
  if (!bus.crc_valid) {
    return SensorStatus::CrcMismatch(PW_STATUS_MSG("Frame CRC-8 mismatch"));
  }
  const int32_t temp_mc =
      static_cast<int32_t>(*raw) * 10 + calibration_offset_mc;
  if (temp_mc < -40000 || temp_mc > 125000) {
    return SensorStatus::OutOfRange(PW_STATUS_MSG("Above 125C sensor limit"));
  }
  return temp_mc;
}
// DOCSTAG: [error-handling-sensor-layer]

// DOCSTAG: [error-handling-top-level]
pw::Result<int32_t, SensorStatus> ReadAverageTempMilliC(
    const FakeBus& bus, int32_t calibration_offset_mc) {
  // PW_TRY_ASSIGN preserves both the SensorStatus code and its message.
  PW_TRY_ASSIGN(const int32_t first,
                ReadTemperatureMilliC(bus, calibration_offset_mc));
  PW_TRY_ASSIGN(const int32_t second,
                ReadTemperatureMilliC(bus, calibration_offset_mc));
  return (first + second) / 2;
}

void LogTemperatureSample(const FakeBus& bus, int32_t calibration_offset_mc) {
  pw::Result<int32_t, SensorStatus> sample =
      ReadAverageTempMilliC(bus, calibration_offset_mc);
  if (!sample.ok()) {
    // Pass the pw::Result directly to PW_LOG_STATUS.
    PW_LOG_ERROR("Temp sample failed: " SENSOR_DEMO_SENSOR_STATUS_FMT,
                 PW_LOG_STATUS(sample));
    return;
  }
  PW_LOG_INFO("Temperature: %ld mC", static_cast<long>(*sample));
}
// DOCSTAG: [error-handling-top-level]

// DOCSTAG: [error-handling-monadic]
pw::Result<int32_t, SensorStatus> ReadTemperatureC(
    const FakeBus& bus, int32_t calibration_offset_mc) {
  return ReadAverageTempMilliC(bus, calibration_offset_mc)
      .transform([](int32_t milli_c) { return milli_c / 1000; })
      .or_else([](SensorStatus err) {
        PW_LOG_WARN("Sensor pipeline failed: " SENSOR_DEMO_SENSOR_STATUS_FMT,
                    PW_LOG_STATUS(err));
      });
}
// DOCSTAG: [error-handling-monadic]

// DOCSTAG: [error-handling-wire-validation]
pw::Status DecodeWireStatus(uint32_t raw_code) {
  // Never static_cast untrusted integers into a status code; out-of-range
  // values can corrupt a bit-packed tokenized status word.
  return pw::StatusFromCodeOrUnknown(raw_code);
}

SensorStatus DecodeSensorStatusCode(uint8_t wire_byte) {
  if (!pw::IsValidEnum<SensorStatusCode>(wire_byte)) {
    return SensorStatus::BusError(PW_STATUS_MSG("Invalid wire status byte"));
  }
  return SensorStatus(static_cast<SensorStatusCode>(wire_byte));
}
// DOCSTAG: [error-handling-wire-validation]

// DOCSTAG: [error-handling-optional]
pw::Optional<int32_t> LookupCachedOffset(bool cache_hit) {
  if (!cache_hit) {
    return std::nullopt;
  }
  return -150;
}

pw::Optional<int32_t> ApplyCachedOffset(bool cache_hit, int32_t raw_mc) {
  PW_TRY_ASSIGN(const int32_t offset, LookupCachedOffset(cache_hit));
  return raw_mc + offset;
}
// DOCSTAG: [error-handling-optional]

// DOCSTAG: [error-handling-generic-logging]
template <typename StatusOrResult>
void LogAnyStatusCode(const StatusOrResult& value) {
  // Logs just the status code in generic code without naming a specific macro.
  PW_LOG_INFO("Operation status code: " PW_LOG_ENUM_VERSIONED_FMT(),
              PW_LOG_ENUM_VERSIONED(value));
}
// DOCSTAG: [error-handling-generic-logging]

using LogString = pw::InlineString<256>;

LogString FormatLog(const char* format, ...) PW_PRINTF_FORMAT(1, 2);

LogString FormatLog(const char* format, ...) {
  LogString text;
  va_list args;
  va_start(args, format);
  const pw::Status status = pw::string::FormatVaList(text, format, args);
  va_end(args);
  PW_TEST_EXPECT_OK(status);
  return text;
}

constexpr bool kMessagesEnabled =
    PW_STATUS_CFG_MESSAGES != PW_STATUS_CFG_MESSAGES_NONE;

TEST(ExampleTests, BitWidthsAndSizes) {
  static_assert(pw::EnumTraits<I2cStatusCode>::kBitWidth == 2);
  static_assert(pw::EnumTraits<SensorStatusCode>::kBitWidth == 3);
  static_assert(pw::EnumTraits<pw_Status>::kBitWidth == 5);

#if PW_STATUS_CFG_MESSAGES == PW_STATUS_CFG_MESSAGES_NONE
  static_assert(sizeof(I2cStatus) == sizeof(uint8_t));
  static_assert(sizeof(SensorStatus) == sizeof(uint8_t));
#elif PW_STATUS_CFG_MESSAGES == PW_STATUS_CFG_MESSAGES_TOKENIZED
  static_assert(sizeof(pw::Status) == sizeof(uint32_t));
  static_assert(sizeof(I2cStatus) == sizeof(uint32_t));
  static_assert(sizeof(SensorStatus) == sizeof(uint32_t));
#elif PW_STATUS_CFG_MESSAGES == PW_STATUS_CFG_MESSAGES_STRING
  static_assert(sizeof(pw::Status) == 2 * sizeof(const char*));
#endif
}

TEST(ExampleTests, StandardStatusWithMessages) {
  int32_t offset = 0;
  PW_TEST_EXPECT_OK(LoadCalibration(0, /*crc_valid=*/true, offset));
  EXPECT_EQ(offset, -150);

  pw::Status bad_sector = LoadCalibration(99, /*crc_valid=*/true, offset);
  EXPECT_EQ(bad_sector, pw::Status::InvalidArgument());
  EXPECT_EQ(bad_sector.has_message(), kMessagesEnabled);

  pw::Status bad_crc = LoadCalibration(0, /*crc_valid=*/false, offset);
  EXPECT_EQ(bad_crc, pw::Status::DataLoss());
  EXPECT_EQ(bad_crc.has_message(), kMessagesEnabled);

  // Equality ignores messages.
  EXPECT_EQ(bad_crc, pw::Status::DataLoss());

  LogCalibrationLoad(0, /*crc_valid=*/false);
}

TEST(ExampleTests, LayeredCustomStatuses) {
  const FakeBus ok_bus{};
  pw::Result<int32_t, SensorStatus> ok_sample =
      ReadAverageTempMilliC(ok_bus, -150);
  PW_TEST_ASSERT_OK(ok_sample);
  EXPECT_EQ(*ok_sample, 24850);

  const FakeBus nack_bus{.ack = false};
  pw::Result<uint16_t, I2cStatus> raw_err = ReadI2cRegister(nack_bus, 0x00);
  ASSERT_FALSE(raw_err.ok());
  EXPECT_TRUE(raw_err.status().IsNack());
  EXPECT_EQ(raw_err.status().has_message(), kMessagesEnabled);

  pw::Result<int32_t, SensorStatus> bus_err =
      ReadAverageTempMilliC(nack_bus, -150);
  ASSERT_FALSE(bus_err.ok());
  EXPECT_TRUE(bus_err.status().IsBusError());
  EXPECT_EQ(bus_err.status().has_message(), kMessagesEnabled);

  const FakeBus bad_crc_bus{.crc_valid = false};
  pw::Result<int32_t, SensorStatus> crc_err =
      ReadAverageTempMilliC(bad_crc_bus, -150);
  ASSERT_FALSE(crc_err.ok());
  EXPECT_TRUE(crc_err.status().IsCrcMismatch());
  EXPECT_EQ(crc_err.status().has_message(), kMessagesEnabled);

  const FakeBus hot_bus{.raw_value = 20000};
  pw::Result<int32_t, SensorStatus> range_err =
      ReadAverageTempMilliC(hot_bus, 0);
  ASSERT_FALSE(range_err.ok());
  EXPECT_TRUE(range_err.status().IsOutOfRange());
  EXPECT_EQ(range_err.status().has_message(), kMessagesEnabled);

  LogTemperatureSample(ok_bus, -150);
  LogTemperatureSample(nack_bus, -150);
  LogAnyStatusCode(crc_err);
}

TEST(ExampleTests, MonadicPipeline) {
  const FakeBus ok_bus{};
  pw::Result<int32_t, SensorStatus> temp_c = ReadTemperatureC(ok_bus, -150);
  PW_TEST_ASSERT_OK(temp_c);
  EXPECT_EQ(*temp_c, 24);

  const FakeBus bad_crc_bus{.crc_valid = false};
  pw::Result<int32_t, SensorStatus> err_c = ReadTemperatureC(bad_crc_bus, -150);
  ASSERT_FALSE(err_c.ok());
  EXPECT_TRUE(err_c.status().IsCrcMismatch());
  EXPECT_EQ(err_c.status().has_message(), kMessagesEnabled);
}

TEST(ExampleTests, WireValidation) {
  EXPECT_EQ(DecodeWireStatus(PW_STATUS_NOT_FOUND), pw::Status::NotFound());
  EXPECT_EQ(DecodeWireStatus(9999), pw::Status::Unknown());

  EXPECT_EQ(DecodeSensorStatusCode(2), SensorStatus::CrcMismatch());
  EXPECT_EQ(DecodeSensorStatusCode(0xFF), SensorStatus::BusError());
}

TEST(ExampleTests, OptionalWithPwTry) {
  EXPECT_EQ(ApplyCachedOffset(/*cache_hit=*/true, 25000), 24850);
  EXPECT_EQ(ApplyCachedOffset(/*cache_hit=*/false, 25000), std::nullopt);
}

#if !__has_include("pw_log_backend/log_backend_uses_pw_tokenizer.h")
TEST(ExampleTests, FormattedLogOutput) {
  const FakeBus bad_crc_bus{.crc_valid = false};
  const pw::Result<int32_t, SensorStatus> err =
      ReadAverageTempMilliC(bad_crc_bus, -150);
  const LogString logged = FormatLog(
      "Temp sample failed: " SENSOR_DEMO_SENSOR_STATUS_FMT, PW_LOG_STATUS(err));
#if PW_STATUS_CFG_MESSAGES == PW_STATUS_CFG_MESSAGES_STRING
  EXPECT_EQ(
      logged,
      LogString("Temp sample failed: CRC_MISMATCH (Frame CRC-8 mismatch)"));
#else
  EXPECT_EQ(logged, LogString("Temp sample failed: CRC_MISMATCH"));
#endif
}
#else
TEST(ExampleTests, TokenizedLogOutput) {
  const FakeBus bad_crc_bus{.crc_valid = false};
  const pw::Result<int32_t, SensorStatus> err =
      ReadAverageTempMilliC(bad_crc_bus, -150);
  const uint32_t logged_word = PW_LOG_STATUS(err);
#if PW_STATUS_CFG_MESSAGES == PW_STATUS_CFG_MESSAGES_TOKENIZED
  const uint32_t expected_word =
      (pw::tokenizer::Hash(" (Frame CRC-8 mismatch)") & 0xFFFFFFF8u) |
      static_cast<uint32_t>(SensorStatusCode::kCrcMismatch);
  EXPECT_EQ(logged_word, expected_word);
  const LogString formatted = FormatLog(
      "Temp sample failed: " SENSOR_DEMO_SENSOR_STATUS_FMT, logged_word);
  EXPECT_EQ(formatted,
            FormatLog("Temp sample failed: ${" SENSOR_DEMO_SENSOR_STATUS_DOMAIN
                      "/3," SENSOR_DEMO_SENSOR_STATUS_DOMAIN "::Message}#%08x",
                      static_cast<unsigned>(expected_word)));
#else
  EXPECT_EQ(logged_word, static_cast<uint32_t>(SensorStatusCode::kCrcMismatch));
  const LogString formatted = FormatLog(
      "Temp sample failed: " SENSOR_DEMO_SENSOR_STATUS_FMT, logged_word);
  EXPECT_EQ(formatted,
            FormatLog("Temp sample failed: ${" SENSOR_DEMO_SENSOR_STATUS_DOMAIN
                      "}#%08x",
                      static_cast<unsigned>(logged_word)));
#endif
}
#endif

}  // namespace
}  // namespace sensor_demo
