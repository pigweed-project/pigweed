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

/**
 * The outcome of a `pw_rpc2` operation, expressed as what the caller should do
 * next. Mirrors `pw::rpc2::RpcCode` / `pw::rpc2::RpcStatus` in `pw_rpc2/status.h`.
 */
export enum RpcStatus {
  OK = 0,
  END_OF_STREAM = 1,
  CANCELLED = 2,
  CLOSED = 3,
  WRITE_CLOSED = 4,
  DISCONNECTED = 5,
  RESOURCE_EXHAUSTED = 6,
  UNAVAILABLE = 7,
  ABORTED = 8,
  UNIMPLEMENTED = 9,
  MESSAGE_TOO_LARGE = 10,
  DATA_ERROR = 11,
  PROTOCOL_ERROR = 12,
  DEADLINE_EXCEEDED = 13,
}

const RPC_STATUS_NAMES: Readonly<Record<RpcStatus, string>> = {
  [RpcStatus.OK]: 'OK',
  [RpcStatus.END_OF_STREAM]: 'END_OF_STREAM',
  [RpcStatus.CANCELLED]: 'CANCELLED',
  [RpcStatus.CLOSED]: 'CLOSED',
  [RpcStatus.WRITE_CLOSED]: 'WRITE_CLOSED',
  [RpcStatus.DISCONNECTED]: 'DISCONNECTED',
  [RpcStatus.RESOURCE_EXHAUSTED]: 'RESOURCE_EXHAUSTED',
  [RpcStatus.UNAVAILABLE]: 'UNAVAILABLE',
  [RpcStatus.ABORTED]: 'ABORTED',
  [RpcStatus.UNIMPLEMENTED]: 'UNIMPLEMENTED',
  [RpcStatus.MESSAGE_TOO_LARGE]: 'MESSAGE_TOO_LARGE',
  [RpcStatus.DATA_ERROR]: 'DATA_ERROR',
  [RpcStatus.PROTOCOL_ERROR]: 'PROTOCOL_ERROR',
  [RpcStatus.DEADLINE_EXCEEDED]: 'DEADLINE_EXCEEDED',
};

/** Returns the canonical uppercase name of an `RpcStatus` code. */
export function rpcStatusName(status: RpcStatus): string {
  return RPC_STATUS_NAMES[status] ?? `UNKNOWN(${status})`;
}

/** Base error carrying a `pw_rpc2` `RpcStatus`. */
export class RpcError extends Error {
  readonly status: RpcStatus;
  override readonly cause?: unknown;

  constructor(status: RpcStatus, message?: string, options?: ErrorOptions) {
    const statusStr = rpcStatusName(status);
    super(message ? `${statusStr}: ${message}` : statusStr, options);
    this.name = 'RpcError';
    this.status = status;
    if (options && 'cause' in options) {
      this.cause = options.cause;
    }
    Object.setPrototypeOf(this, new.target.prototype);
  }
}

/** Thrown when an incoming `pw_rpc2` packet header is malformed. */
export class PacketDecodeError extends RpcError {
  constructor(message = 'Malformed RPC packet', options?: ErrorOptions) {
    super(RpcStatus.PROTOCOL_ERROR, message, options);
    this.name = 'PacketDecodeError';
  }
}

/** Thrown when an RPC message payload fails to serialize or deserialize. */
export class PayloadDecodeError extends RpcError {
  constructor(
    message = 'Failed to decode RPC message payload',
    options?: ErrorOptions,
  ) {
    super(RpcStatus.DATA_ERROR, message, options);
    this.name = 'PayloadDecodeError';
  }
}

/** Thrown when the 3-way `pw_rpc2` connection handshake fails. */
export class HandshakeError extends RpcError {
  constructor(message?: string, options?: ErrorOptions);
  constructor(status: RpcStatus, message?: string, options?: ErrorOptions);
  constructor(
    statusOrMessage: RpcStatus | string = RpcStatus.PROTOCOL_ERROR,
    messageOrOptions?: string | ErrorOptions,
    options?: ErrorOptions,
  ) {
    if (typeof statusOrMessage === 'string') {
      super(
        RpcStatus.PROTOCOL_ERROR,
        statusOrMessage,
        typeof messageOrOptions === 'object' ? messageOrOptions : options,
      );
    } else {
      super(
        statusOrMessage,
        typeof messageOrOptions === 'string'
          ? messageOrOptions
          : 'RPC handshake failed',
        typeof messageOrOptions === 'object' ? messageOrOptions : options,
      );
    }
    this.name = 'HandshakeError';
  }
}
