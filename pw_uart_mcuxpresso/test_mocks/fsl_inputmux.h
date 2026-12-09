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
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t inputmux_signal_t;

enum {
  kINPUTMUX_Flexcomm0RxToDmac0Ch0RequestEna = 0U,
  kINPUTMUX_Flexcomm0TxToDmac0Ch1RequestEna = 1U,
};

extern void* const kMockInputmuxBase;
#define INPUTMUX kMockInputmuxBase

void INPUTMUX_Init(void* base);
void INPUTMUX_EnableSignal(void* base, inputmux_signal_t signal, bool enable);
void INPUTMUX_Deinit(void* base);

#ifdef __cplusplus
}
#endif
