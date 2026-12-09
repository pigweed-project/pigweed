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

#include <stddef.h>
#include <stdint.h>

#include "fsl_dma.h"    // IWYU pragma: export
#include "fsl_usart.h"  // IWYU pragma: export

#ifdef __cplusplus
extern "C" {
#endif

typedef struct _usart_dma_handle usart_dma_handle_t;

typedef void (*usart_dma_transfer_callback_t)(USART_Type* base,
                                              usart_dma_handle_t* handle,
                                              status_t status,
                                              void* userData);

struct _usart_dma_handle {
  USART_Type* base;
  usart_dma_transfer_callback_t callback;
  void* userData;
  size_t rxDataSizeAll;
  size_t txDataSizeAll;
  dma_handle_t* txDmaHandle;
  dma_handle_t* rxDmaHandle;
  volatile uint8_t txState;
  volatile uint8_t rxState;
};

status_t USART_TransferCreateHandleDMA(USART_Type* base,
                                       usart_dma_handle_t* handle,
                                       usart_dma_transfer_callback_t callback,
                                       void* userData,
                                       dma_handle_t* txDmaHandle,
                                       dma_handle_t* rxDmaHandle);
status_t USART_TransferSendDMA(USART_Type* base,
                               usart_dma_handle_t* handle,
                               usart_transfer_t* xfer);
status_t USART_TransferReceiveDMA(USART_Type* base,
                                  usart_dma_handle_t* handle,
                                  usart_transfer_t* xfer);
void USART_TransferAbortSendDMA(USART_Type* base, usart_dma_handle_t* handle);
void USART_TransferAbortReceiveDMA(USART_Type* base,
                                   usart_dma_handle_t* handle);
status_t USART_TransferGetReceiveCountDMA(USART_Type* base,
                                          usart_dma_handle_t* handle,
                                          uint32_t* count);
status_t USART_TransferGetSendCountDMA(USART_Type* base,
                                       usart_dma_handle_t* handle,
                                       uint32_t* count);

#ifdef __cplusplus
}
#endif
