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

#include "fsl_clock.h"   // IWYU pragma: export
#include "fsl_common.h"  // IWYU pragma: export

#ifdef __cplusplus
extern "C" {
#endif

enum {
  kStatus_USART_TxBusy = 5200,
  kStatus_USART_RxBusy = 5201,
  kStatus_USART_TxIdle = 5202,
  kStatus_USART_RxIdle = 5203,
  kStatus_USART_TxError = 5207,
  kStatus_USART_RxRingBufferOverrun = 5208,
  kStatus_USART_RxError = 5209,
  kStatus_USART_BaudrateNotSupport = 5213,
};

enum _usart_interrupt_enable {
  kUSART_TxIdleInterruptEnable = (1U << 19U),
};

#define USART_FIFOSTAT_TXEMPTY_MASK (0x10U)
#define USART_FIFOSTAT_TXEMPTY_SHIFT (4U)
#define USART_FIFOSTAT_TXEMPTY(x)                                  \
  (((uint32_t)(((uint32_t)(x)) << USART_FIFOSTAT_TXEMPTY_SHIFT)) & \
   USART_FIFOSTAT_TXEMPTY_MASK)

typedef struct _USART_Type {
  volatile uint32_t FIFOSTAT;
} USART_Type;

typedef enum _usart_parity_mode {
  kUSART_ParityDisabled = 0x0U,
  kUSART_ParityEven = 0x2U,
  kUSART_ParityOdd = 0x3U,
} usart_parity_mode_t;

typedef enum _usart_stop_bit_count {
  kUSART_OneStopBit = 0U,
  kUSART_TwoStopBit = 1U,
} usart_stop_bit_count_t;

typedef struct _usart_config {
  uint32_t baudRate_Bps;
  usart_parity_mode_t parityMode;
  usart_stop_bit_count_t stopBitCount;
  bool enableRx;
  bool enableTx;
  bool enableHardwareFlowControl;
} usart_config_t;

typedef struct _usart_transfer {
  union {
    uint8_t* data;
    uint8_t* rxData;
    const uint8_t* txData;
  };
  size_t dataSize;
} usart_transfer_t;

typedef struct _usart_handle usart_handle_t;

typedef void (*usart_transfer_callback_t)(USART_Type* base,
                                          usart_handle_t* handle,
                                          status_t status,
                                          void* userData);

struct _usart_handle {
  const uint8_t* volatile txData;
  volatile size_t txDataSize;
  size_t txDataSizeAll;
  uint8_t* volatile rxData;
  volatile size_t rxDataSize;
  size_t rxDataSizeAll;

  uint8_t* rxRingBuffer;
  size_t rxRingBufferSize;
  volatile uint16_t rxRingBufferHead;
  volatile uint16_t rxRingBufferTail;

  usart_transfer_callback_t callback;
  void* userData;

  volatile uint8_t txState;
  volatile uint8_t rxState;
};

void USART_GetDefaultConfig(usart_config_t* config);
status_t USART_Init(USART_Type* base,
                    const usart_config_t* config,
                    uint32_t srcClock_Hz);
void USART_Deinit(USART_Type* base);
status_t USART_SetBaudRate(USART_Type* base,
                           uint32_t baudrate_Bps,
                           uint32_t srcClock_Hz);
void USART_EnableCTS(USART_Type* base, bool enable);
void USART_EnableTxDMA(USART_Type* base, bool enable);
void USART_DisableInterrupts(USART_Type* base, uint32_t mask);

status_t USART_TransferCreateHandle(USART_Type* base,
                                    usart_handle_t* handle,
                                    usart_transfer_callback_t callback,
                                    void* userData);
void USART_TransferStartRingBuffer(USART_Type* base,
                                   usart_handle_t* handle,
                                   uint8_t* ringBuffer,
                                   size_t ringBufferSize);
void USART_TransferStopRingBuffer(USART_Type* base, usart_handle_t* handle);
size_t USART_TransferGetRxRingBufferLength(usart_handle_t* handle);
status_t USART_TransferSendNonBlocking(USART_Type* base,
                                       usart_handle_t* handle,
                                       usart_transfer_t* xfer);
void USART_TransferAbortSend(USART_Type* base, usart_handle_t* handle);
status_t USART_TransferReceiveNonBlocking(USART_Type* base,
                                          usart_handle_t* handle,
                                          usart_transfer_t* xfer,
                                          size_t* receivedBytes);
void USART_TransferAbortReceive(USART_Type* base, usart_handle_t* handle);

#ifdef __cplusplus
}
#endif
