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

import { ReliableSocket } from 'pigweedjs/pw_transport';

import { HandshakeError, RpcStatus } from './status';

/** Little-endian uint32 magic `'PRPC'` (`[0x50, 0x52, 0x50, 0x43]`). */
export const HANDSHAKE_MAGIC = 0x43505250;

/** Highest `pw_rpc2` wire protocol version supported by this implementation. */
export const PROTOCOL_VERSION = 1;

/** Wire size of a `pw_rpc2` handshake packet in version 1. */
export const HANDSHAKE_WIRE_SIZE_BYTES = 8;

/** Default timeout in milliseconds for completing the 3-way handshake. */
export const DEFAULT_HANDSHAKE_TIMEOUT_MS = 5000;

/** Maximum finite `setTimeout` delay in milliseconds (`2^31 - 1`, ~24.85 days). */
export const MAX_TIMEOUT_MS = 0x7fffffff;

/** Handshake packet types for the 3-way connection establishment sequence. */
export enum HandshakeType {
  SYN = 1,
  SYN_ACK = 2,
  ACK = 3,
}

/** Decoded fields of a `pw_rpc2` handshake packet. */
export interface DecodedHandshakePacket {
  version: number;
  type: HandshakeType;
}

/** Options controlling {@link performClientHandshake} and {@link performServerHandshake}. */
export interface HandshakeOptions {
  /** Highest protocol version supported locally (default: {@link PROTOCOL_VERSION}). */
  localMaxVersion?: number;
  /**
   * Maximum time in milliseconds allowed for the handshake to complete before
   * failing with {@link RpcStatus.DEADLINE_EXCEEDED} (default: `5000`).
   * Pass `Infinity` to disable the timeout.
   */
  handshakeTimeoutMs?: number;
  /** Optional signal to abort the handshake with {@link RpcStatus.CANCELLED}. */
  signal?: AbortSignal;
}

/**
 * Encodes and decodes 8-byte `pw_rpc2` handshake packets.
 *
 * Wire layout (little-endian):
 * - `[0..3]`: `magic` (`uint32`, `0x43505250` = `'PRPC'`)
 * - `[4]`: `version` (`uint8`, non-zero)
 * - `[5]`: `type` (`uint8`, `1` = `SYN`, `2` = `SYN_ACK`, `3` = `ACK`)
 * - `[6..7]`: `reserved` (`uint16`, written as `0`, ignored on receipt)
 */
export class HandshakePacket {
  constructor(
    readonly type: HandshakeType,
    readonly version: number = PROTOCOL_VERSION,
  ) {}

  /** Encodes this handshake packet into an 8-byte little-endian `Uint8Array`. */
  encode(reserved = 0): Uint8Array {
    return HandshakePacket.encode(this.type, this.version, reserved);
  }

  /** Encodes a handshake packet with the given `type`, `version`, and optional `reserved` field. */
  static encode(
    type: HandshakeType,
    version: number = PROTOCOL_VERSION,
    reserved = 0,
  ): Uint8Array {
    const out = new Uint8Array(HANDSHAKE_WIRE_SIZE_BYTES);
    const view = new DataView(out.buffer, out.byteOffset, out.byteLength);
    view.setUint32(0, HANDSHAKE_MAGIC, true);
    out[4] = version & 0xff;
    out[5] = type & 0xff;
    view.setUint16(6, reserved & 0xffff, true);
    return out;
  }

  /**
   * Decodes an 8-byte (or longer) handshake packet, ignoring `reserved` and
   * trailing bytes. Throws {@link HandshakeError} on invalid magic, version, or type.
   */
  static decode(buffer: Uint8Array): DecodedHandshakePacket {
    if (buffer.byteLength < HANDSHAKE_WIRE_SIZE_BYTES) {
      throw new HandshakeError(
        RpcStatus.PROTOCOL_ERROR,
        `Handshake packet shorter than ${HANDSHAKE_WIRE_SIZE_BYTES} bytes (${buffer.byteLength} bytes)`,
      );
    }
    const view = new DataView(
      buffer.buffer,
      buffer.byteOffset,
      buffer.byteLength,
    );
    const magic = view.getUint32(0, true);
    if (magic !== HANDSHAKE_MAGIC) {
      throw new HandshakeError(
        RpcStatus.PROTOCOL_ERROR,
        `Invalid handshake magic: 0x${magic.toString(16)}`,
      );
    }
    const version = buffer[4];
    if (version === 0) {
      throw new HandshakeError(
        RpcStatus.PROTOCOL_ERROR,
        'Handshake protocol version cannot be 0',
      );
    }
    const type = buffer[5];
    if (
      type !== HandshakeType.SYN &&
      type !== HandshakeType.SYN_ACK &&
      type !== HandshakeType.ACK
    ) {
      throw new HandshakeError(
        RpcStatus.PROTOCOL_ERROR,
        `Invalid handshake packet type: ${type}`,
      );
    }
    return { version, type: type as HandshakeType };
  }
}

async function writeHandshakePacket(
  socket: ReliableSocket,
  type: HandshakeType,
  version: number,
  signal: AbortSignal,
): Promise<void> {
  const ok = await socket.write(HandshakePacket.encode(type, version), signal);
  if (!ok) {
    throw new HandshakeError(
      RpcStatus.DISCONNECTED,
      `Socket closed while sending handshake ${HandshakeType[type]}`,
    );
  }
}

async function readHandshakePacket(
  socket: ReliableSocket,
  expectedType: HandshakeType,
): Promise<DecodedHandshakePacket> {
  const bytes = await socket.read();
  if (bytes === null) {
    throw new HandshakeError(
      RpcStatus.DISCONNECTED,
      `Socket closed while awaiting handshake ${HandshakeType[expectedType]}`,
    );
  }
  const decoded = HandshakePacket.decode(bytes);
  if (decoded.type !== expectedType) {
    throw new HandshakeError(
      RpcStatus.PROTOCOL_ERROR,
      `Expected handshake ${HandshakeType[expectedType]}, received ${HandshakeType[decoded.type]}`,
    );
  }
  return decoded;
}

/** Validates `localMaxVersion` and `handshakeTimeoutMs`, throwing `RangeError` if invalid. */
export function validateHandshakeOptions(
  localMaxVersion: number,
  handshakeTimeoutMs: number,
): void {
  if (
    !Number.isInteger(localMaxVersion) ||
    localMaxVersion < 1 ||
    localMaxVersion > 0xff
  ) {
    throw new RangeError(`Invalid local protocol version: ${localMaxVersion}`);
  }
  if (
    handshakeTimeoutMs !== Number.POSITIVE_INFINITY &&
    (!Number.isFinite(handshakeTimeoutMs) ||
      handshakeTimeoutMs < 0 ||
      handshakeTimeoutMs > MAX_TIMEOUT_MS)
  ) {
    throw new RangeError(
      `Invalid handshake timeout: ${handshakeTimeoutMs} (expected 0..${MAX_TIMEOUT_MS} or Infinity)`,
    );
  }
}

async function closeSocketQuietly(socket: ReliableSocket): Promise<void> {
  try {
    await socket.close();
  } catch {
    // Ignore socket close error during handshake failure cleanup.
  }
}

async function runHandshake(
  socket: ReliableSocket,
  options: HandshakeOptions | undefined,
  exchange: (localMaxVersion: number, signal: AbortSignal) => Promise<number>,
): Promise<number> {
  const localMaxVersion = options?.localMaxVersion ?? PROTOCOL_VERSION;
  const handshakeTimeoutMs =
    options?.handshakeTimeoutMs ?? DEFAULT_HANDSHAKE_TIMEOUT_MS;
  const externalSignal = options?.signal;
  validateHandshakeOptions(localMaxVersion, handshakeTimeoutMs);

  if (externalSignal?.aborted) {
    await closeSocketQuietly(socket);
    throw new HandshakeError(RpcStatus.CANCELLED, 'Handshake aborted', {
      cause: externalSignal.reason,
    });
  }

  const controller = new AbortController();
  let settled = false;
  let abortError: HandshakeError | null = null;
  let timer: ReturnType<typeof setTimeout> | undefined;
  let rejectAbort!: (err: HandshakeError) => void;
  const abortPromise = new Promise<never>((_resolve, reject) => {
    rejectAbort = reject;
  });
  // Prevent unhandled rejections if the exchange finishes before or concurrently with abort.
  abortPromise.catch(() => undefined);

  const onExternalAbort = () => {
    triggerAbort(
      new HandshakeError(RpcStatus.CANCELLED, 'Handshake aborted', {
        cause: externalSignal?.reason,
      }),
    );
  };

  const cleanup = () => {
    if (settled) return;
    settled = true;
    if (timer !== undefined) {
      clearTimeout(timer);
      timer = undefined;
    }
    if (externalSignal) {
      externalSignal.removeEventListener('abort', onExternalAbort);
    }
  };

  const triggerAbort = (err: HandshakeError) => {
    if (settled || abortError !== null) return;
    abortError = err;
    cleanup();
    controller.abort(err);
    void closeSocketQuietly(socket);
    rejectAbort(err);
  };

  if (externalSignal) {
    externalSignal.addEventListener('abort', onExternalAbort, { once: true });
  }
  if (handshakeTimeoutMs !== Number.POSITIVE_INFINITY) {
    timer = setTimeout(() => {
      triggerAbort(
        new HandshakeError(
          RpcStatus.DEADLINE_EXCEEDED,
          `Handshake timed out after ${handshakeTimeoutMs} ms`,
        ),
      );
    }, handshakeTimeoutMs);
  }

  try {
    const exchangePromise = exchange(localMaxVersion, controller.signal);
    exchangePromise.then(cleanup, cleanup);
    exchangePromise.catch(() => undefined);
    const negotiated = await Promise.race([exchangePromise, abortPromise]);
    cleanup();
    return negotiated;
  } catch (err) {
    cleanup();
    await closeSocketQuietly(socket);
    if (abortError !== null) {
      throw abortError;
    }
    if (err instanceof HandshakeError) {
      throw err;
    }
    throw new HandshakeError(
      RpcStatus.PROTOCOL_ERROR,
      err instanceof Error ? err.message : String(err),
      { cause: err },
    );
  }
}

/**
 * Performs the client (initiator) side of the 3-way `pw_rpc2` handshake:
 * 1. Sends `SYN(localMaxVersion)`
 * 2. Reads `SYN_ACK(negotiatedVersion)` and verifies `negotiatedVersion <= localMaxVersion`
 * 3. Sends `ACK(negotiatedVersion)`
 *
 * Closes `socket` and rejects with {@link HandshakeError} on failure, timeout, or abort.
 */
export async function performClientHandshake(
  socket: ReliableSocket,
  options?: HandshakeOptions,
): Promise<number> {
  return runHandshake(socket, options, async (localMaxVersion, signal) => {
    await writeHandshakePacket(
      socket,
      HandshakeType.SYN,
      localMaxVersion,
      signal,
    );
    const synAck = await readHandshakePacket(socket, HandshakeType.SYN_ACK);
    if (synAck.version > localMaxVersion) {
      throw new HandshakeError(
        RpcStatus.PROTOCOL_ERROR,
        `Server SYN_ACK negotiated version ${synAck.version} exceeds client max version ${localMaxVersion}`,
      );
    }
    const negotiatedVersion = synAck.version;
    await writeHandshakePacket(
      socket,
      HandshakeType.ACK,
      negotiatedVersion,
      signal,
    );
    return negotiatedVersion;
  });
}

/**
 * Performs the server (responder) side of the 3-way `pw_rpc2` handshake:
 * 1. Reads `SYN(peerMaxVersion)` and selects `negotiatedVersion = Math.min(localMaxVersion, peerMaxVersion)`
 * 2. Sends `SYN_ACK(negotiatedVersion)`
 * 3. Reads `ACK(ackVersion)` and verifies `ackVersion === negotiatedVersion`
 *
 * Closes `socket` and rejects with {@link HandshakeError} on failure, timeout, or abort.
 */
export async function performServerHandshake(
  socket: ReliableSocket,
  options?: HandshakeOptions,
): Promise<number> {
  return runHandshake(socket, options, async (localMaxVersion, signal) => {
    const syn = await readHandshakePacket(socket, HandshakeType.SYN);
    const negotiatedVersion = Math.min(localMaxVersion, syn.version);
    await writeHandshakePacket(
      socket,
      HandshakeType.SYN_ACK,
      negotiatedVersion,
      signal,
    );
    const ack = await readHandshakePacket(socket, HandshakeType.ACK);
    if (ack.version !== negotiatedVersion) {
      throw new HandshakeError(
        RpcStatus.PROTOCOL_ERROR,
        `Client ACK version ${ack.version} does not match negotiated version ${negotiatedVersion}`,
      );
    }
    return negotiatedVersion;
  });
}
