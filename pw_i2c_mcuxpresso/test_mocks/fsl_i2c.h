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

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int32_t status_t;

#define kStatus_Success 0

enum {
  kStatus_I2C_Busy = 2600,
  kStatus_I2C_Nak = 2602,
  kStatus_I2C_InvalidParameter = 2603,
  kStatus_I2C_ArbitrationLost = 2605,
  kStatus_I2C_Timeout = 2610,
  kStatus_I2C_Addr_Nak = 2611,
  kStatus_I2C_EventTimeout = 2612,
  kStatus_I2C_SclLowTimeout = 2613,
};

typedef struct _I2C_Type {
  uint32_t placeholder;
} I2C_Type;

#define I2C11_BASE 0x4020C000U

// inclusive-language: disable
enum _i2c_status_flags {
  kI2C_MasterPendingFlag = 1U << 0,
  kI2C_MasterArbitrationLostFlag = 1U << 4,
  kI2C_MasterIdleFlag = 1U << 5,
  kI2C_MasterStartStopErrorFlag = 1U << 6,
  kI2C_EventTimeoutFlag = 1U << 24,
  kI2C_SclTimeoutFlag = 1U << 25,
};

enum _i2c_interrupt_enable {
  kI2C_MasterPendingInterruptEnable = 1U << 0,
  kI2C_MasterArbitrationLostInterruptEnable = 1U << 4,
  kI2C_MasterStartStopErrorInterruptEnable = 1U << 6,
  kI2C_EventTimeoutInterruptEnable = 1U << 24,
  kI2C_SclTimeoutInterruptEnable = 1U << 25,
  kI2C_MasterAllInterruptEnable = kI2C_MasterPendingInterruptEnable |
                                  kI2C_MasterArbitrationLostInterruptEnable |
                                  kI2C_MasterStartStopErrorInterruptEnable,
};

typedef enum _i2c_direction {
  kI2C_Write = 0U,
  kI2C_Read = 1U,
} i2c_direction_t;

typedef struct _i2c_master_config {
  bool enableMaster;
  uint32_t baudRate_Bps;
  bool enableTimeout;
  uint8_t timeout_Ms;
} i2c_master_config_t;

typedef struct _i2c_master_transfer i2c_master_transfer_t;
typedef struct _i2c_master_handle i2c_master_handle_t;

typedef void (*i2c_master_transfer_callback_t)(I2C_Type* base,
                                               i2c_master_handle_t* handle,
                                               status_t completion_status,
                                               void* user_data);

enum _i2c_master_transfer_flags {
  kI2C_TransferDefaultFlag = 0x00U,
  kI2C_TransferNoStartFlag = 0x01U,
  kI2C_TransferRepeatedStartFlag = 0x02U,
  kI2C_TransferNoStopFlag = 0x04U,
};

struct _i2c_master_transfer {
  uint32_t flags;
  uint8_t slaveAddress;
  i2c_direction_t direction;
  uint32_t subaddress;
  size_t subaddressSize;
  void* data;
  size_t dataSize;
};

struct _i2c_master_handle {
  uint8_t state;
  uint32_t transferCount;
  i2c_master_transfer_callback_t completionCallback;
  void* userData;
};

void I2C_MasterGetDefaultConfig(i2c_master_config_t* master_config);
void I2C_MasterInit(I2C_Type* base,
                    const i2c_master_config_t* master_config,
                    uint32_t src_clock_hz);
void I2C_MasterDeinit(I2C_Type* base);
void I2C_DisableInterrupts(I2C_Type* base, uint32_t interrupt_mask);
uint32_t I2C_GetEnabledInterrupts(I2C_Type* base);
uint32_t I2C_GetStatusFlags(I2C_Type* base);
status_t I2C_MasterStop(I2C_Type* base);
void I2C_MasterSetTimeoutValue(I2C_Type* base,
                               uint8_t timeout_ms,
                               uint32_t src_clock_hz);
void I2C_MasterTransferCreateHandle(I2C_Type* base,
                                    i2c_master_handle_t* handle,
                                    i2c_master_transfer_callback_t callback,
                                    void* user_data);
status_t I2C_MasterTransferNonBlocking(I2C_Type* base,
                                       i2c_master_handle_t* handle,
                                       i2c_master_transfer_t* xfer);
status_t I2C_MasterTransferAbort(I2C_Type* base, i2c_master_handle_t* handle);
// inclusive-language: enable

#ifdef __cplusplus
}
#endif
