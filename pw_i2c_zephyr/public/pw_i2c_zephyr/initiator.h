// Copyright 2025 The Pigweed Authors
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

#include <zephyr/device.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/dt-bindings/i2c/i2c.h>

#include <cstdint>

#include "pw_i2c/initiator.h"
#include "pw_sync/lock_annotations.h"
#include "pw_sync/mutex.h"

namespace pw::i2c {

namespace internal {

// Holds the mutex owned by ZephyrInitiator in a base class inherited before
// GenericZephyrInitiator so the mutex is constructed before and destroyed after
// GenericZephyrInitiator.
struct ZephyrInitiatorMutexStorage {
  sync::Mutex owned_mutex;
};

}  // namespace internal

/// @module{pw_i2c_zephyr}

/// I2C initiator for a Zephyr I2C device that is synchronized by an externally
/// provided `pw::sync::Mutex`.
///
/// The constructors are `constexpr`, so instances can be declared `constinit`.
/// Use `ZephyrInitiator` to have the initiator own its mutex instead.
///
/// @pre Even when this initiator is `constinit`, `pw::sync::Mutex` is
/// dynamically initialized at boot on Zephyr. The provided `mutex` must be
/// initialized before calling `Enable()` or any transfer method, and must
/// outlive this object.
class GenericZephyrInitiator : public Initiator {
 public:
  /// I2C bitrates defined in `zephyr/dt-bindings/i2c/i2c.h`.
  enum class BitRate : uint32_t {
    // Use I2C_SPEED_SET(...) to set enum value so it can be used by
    // i2c_configure(...)
    /// Standard mode (100 kHz).
    kStandard100kHz = I2C_SPEED_SET(I2C_SPEED_STANDARD),
    /// Fast mode (400 kHz).
    kFast400kHz = I2C_SPEED_SET(I2C_SPEED_FAST),
    /// Fast mode plus (1 MHz).
    kFastPlus1MHz = I2C_SPEED_SET(I2C_SPEED_FAST_PLUS),
    /// High-speed mode (3.4 MHz).
    kHigh3p4MHz = I2C_SPEED_SET(I2C_SPEED_HIGH),
    /// Ultra-fast mode (5 MHz).
    kUltra5MHz = I2C_SPEED_SET(I2C_SPEED_ULTRA),
  };

  /// Constructs a `GenericZephyrInitiator` using the bitrate configured in
  /// devicetree.
  ///
  /// @param[in] dev Zephyr I2C device.
  /// @param[in,out] mutex Mutex that serializes bus access. Must outlive this
  /// object.
  ///
  /// @pre `mutex` must be initialized before any methods are called on this
  /// object.
  constexpr GenericZephyrInitiator(const struct device* dev, sync::Mutex& mutex)
      : Initiator(Initiator::Feature::kStandard),
        mutex_(mutex),
        dev_(dev),
        config_(I2C_MODE_CONTROLLER | I2C_SPEED_SET(I2C_SPEED_DT)) {}

  /// Constructs a `GenericZephyrInitiator` with an explicitly configured
  /// bitrate, for example when the vendor doesn't support
  /// `I2C_SPEED_SET(I2C_SPEED_DT)`.
  ///
  /// @param[in] dev Zephyr I2C device.
  /// @param[in] bitrate I2C bus bitrate.
  /// @param[in,out] mutex Mutex that serializes bus access. Must outlive this
  /// object.
  ///
  /// @pre `mutex` must be initialized before any methods are called on this
  /// object.
  constexpr GenericZephyrInitiator(const struct device* dev,
                                   BitRate bitrate,
                                   sync::Mutex& mutex)
      : Initiator(Initiator::Feature::kStandard),
        mutex_(mutex),
        dev_(dev),
        config_(I2C_MODE_CONTROLLER | static_cast<uint32_t>(bitrate)) {}

  GenericZephyrInitiator(const GenericZephyrInitiator&) = delete;
  GenericZephyrInitiator& operator=(const GenericZephyrInitiator&) = delete;
  GenericZephyrInitiator(GenericZephyrInitiator&&) = delete;
  GenericZephyrInitiator& operator=(GenericZephyrInitiator&&) = delete;

  /// Initializes (if deferred) and configures the underlying Zephyr I2C device.
  ///
  /// @pre The `mutex` passed at construction must be initialized.
  void Enable() PW_LOCKS_EXCLUDED(mutex_);

 private:
  Status DoWriteReadFor(Address device_address,
                        ConstByteSpan tx_buffer,
                        ByteSpan rx_buffer,
                        chrono::SystemClock::duration timeout) override
      PW_LOCKS_EXCLUDED(mutex_);

  sync::Mutex& mutex_;
  const struct device* dev_ PW_GUARDED_BY(mutex_);
  const uint32_t config_ PW_GUARDED_BY(mutex_);
};

/// `GenericZephyrInitiator` that owns its `pw::sync::Mutex`.
class ZephyrInitiator final : private internal::ZephyrInitiatorMutexStorage,
                              public GenericZephyrInitiator {
 public:
  /// Constructs a `ZephyrInitiator` using the bitrate configured in devicetree.
  ///
  /// @param[in] dev Zephyr I2C device.
  ZephyrInitiator(const struct device* dev)
      : internal::ZephyrInitiatorMutexStorage(),
        GenericZephyrInitiator(dev, owned_mutex) {}

  /// Constructs a `ZephyrInitiator` with an explicitly configured bitrate, for
  /// example when the vendor doesn't support `I2C_SPEED_SET(I2C_SPEED_DT)`.
  ///
  /// @param[in] dev Zephyr I2C device.
  /// @param[in] bitrate I2C bus bitrate.
  ZephyrInitiator(const struct device* dev, BitRate bitrate)
      : internal::ZephyrInitiatorMutexStorage(),
        GenericZephyrInitiator(dev, bitrate, owned_mutex) {}
};

/// @endmodule

}  // namespace pw::i2c
