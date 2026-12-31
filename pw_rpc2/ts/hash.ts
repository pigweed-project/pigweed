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

const HASH_CONSTANT = 65599;
let utf8Encoder: TextEncoder | undefined;

/**
 * Computes the 32-bit unsigned 65599 polynomial rolling hash over the UTF-8
 * bytes of `name`, matching Pigweed's C++ `pw_rpc2` ID calculation.
 */
export function hash65599(name: string): number {
  utf8Encoder ??= new TextEncoder();
  const bytes = utf8Encoder.encode(name);
  let hashValue = bytes.length >>> 0;
  let coefficient = HASH_CONSTANT;
  for (let i = 0; i < bytes.length; i++) {
    hashValue = (hashValue + Math.imul(coefficient, bytes[i])) >>> 0;
    coefficient = Math.imul(coefficient, HASH_CONSTANT) >>> 0;
  }
  return hashValue >>> 0;
}

/** Alias for `hash65599` used to compute service and method IDs. */
export const rpcId = hash65599;
