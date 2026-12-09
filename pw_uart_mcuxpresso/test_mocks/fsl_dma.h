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

#include "fsl_common.h"  // IWYU pragma: export

#ifdef __cplusplus
extern "C" {
#endif

#define DMA_MAX_TRANSFER_COUNT 0x400U

#define DMA_CHANNEL_INDEX(base, channel) \
  ((void)(base), (uint8_t)(((uint8_t)(channel)) & 0x1FU))

typedef struct _DMA_Type {
  uint32_t placeholder;
} DMA_Type;

uint32_t MockDmaCommonRegGet_INTENSET(DMA_Type* base, uint32_t channel);
uint32_t MockDmaCommonRegGet_INTA(DMA_Type* base, uint32_t channel);
uint32_t MockDmaCommonRegGet_INTB(DMA_Type* base, uint32_t channel);
void MockDmaCommonRegSet_INTA(DMA_Type* base, uint32_t channel, uint32_t value);
void MockDmaCommonRegSet_INTB(DMA_Type* base, uint32_t channel, uint32_t value);

#define DMA_COMMON_REG_GET(base, channel, reg) \
  MockDmaCommonRegGet_##reg((base), (channel))

// Models write-1-to-clear registers (INTA and INTB). Do not use on
// write-1-to-set registers.
#define DMA_COMMON_REG_SET(base, channel, reg, value) \
  MockDmaCommonRegSet_##reg((base), (channel), (uint32_t)(value))

typedef enum _dma_priority {
  kDMA_ChannelPriority0 = 0,
  kDMA_ChannelPriority1,
  kDMA_ChannelPriority2,
  kDMA_ChannelPriority3,
  kDMA_ChannelPriority4,
  kDMA_ChannelPriority5,
  kDMA_ChannelPriority6,
  kDMA_ChannelPriority7,
} dma_priority_t;

struct _dma_handle;

typedef void (*dma_callback)(struct _dma_handle* handle,
                             void* user_data,
                             bool transfer_done,
                             uint32_t intmode);

typedef struct _dma_handle {
  dma_callback callback;
  void* userData;
  DMA_Type* base;
  uint8_t channel;
} dma_handle_t;

void DMA_Init(DMA_Type* base);
void DMA_CreateHandle(dma_handle_t* handle, DMA_Type* base, uint32_t channel);
void DMA_EnableChannel(DMA_Type* base, uint32_t channel);
void DMA_DisableChannel(DMA_Type* base, uint32_t channel);
void DMA_SetChannelPriority(DMA_Type* base,
                            uint32_t channel,
                            dma_priority_t priority);
bool DMA_ChannelIsActive(DMA_Type* base, uint32_t channel);
bool DMA_ChannelIsBusy(DMA_Type* base, uint32_t channel);
void DMA_EnableChannelInterrupts(DMA_Type* base, uint32_t channel);
void DMA_DisableChannelInterrupts(DMA_Type* base, uint32_t channel);
uint32_t DMA_GetRemainingBytes(DMA_Type* base, uint32_t channel);

#ifdef __cplusplus
}
#endif
