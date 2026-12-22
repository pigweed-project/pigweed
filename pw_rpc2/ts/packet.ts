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

import { PacketDecodeError, RpcStatus } from './status';

/** Bit flags encoded in the lower 3 bits of a `pw_rpc2` packet type byte. */
export enum PacketFlag {
  SERVER = 0x01,
  HAS_PAYLOAD = 0x02,
  START = 0x04,
}

/** Stream/call closing mode encoded in bits 3..4 of a packet type byte (pre-shifted). */
export enum CloseMode {
  OPEN = 0x00,
  STREAM_END = 0x08,
  OK_TERMINAL = 0x10,
  ERROR_TERMINAL = 0x18,
}

const CLOSE_MODE_MASK = 0x18;

/** Valid wire-level `pw_rpc2` packet type bytes. */
export enum PacketType {
  CLIENT_MESSAGE = 0x02,
  SERVER_MESSAGE = 0x03,
  OPEN_STREAM = 0x04,
  OPEN_STREAM_WITH_PAYLOAD = 0x06,
  CLIENT_STREAM_END = 0x08,
  SERVER_STREAM_END = 0x09,
  CLIENT_FINAL_MESSAGE = 0x0a,
  SERVER_FINAL_MESSAGE = 0x0b,
  OPEN_EMPTY_STREAM = 0x0c,
  REQUEST = 0x0e,
  SERVER_FINISH = 0x11,
  RESPONSE = 0x13,
  CLIENT_ERROR = 0x18,
  SERVER_ERROR = 0x19,
}

const VALID_PACKET_TYPE_MASK =
  (1 << PacketType.CLIENT_MESSAGE) |
  (1 << PacketType.SERVER_MESSAGE) |
  (1 << PacketType.OPEN_STREAM) |
  (1 << PacketType.OPEN_STREAM_WITH_PAYLOAD) |
  (1 << PacketType.CLIENT_STREAM_END) |
  (1 << PacketType.SERVER_STREAM_END) |
  (1 << PacketType.CLIENT_FINAL_MESSAGE) |
  (1 << PacketType.SERVER_FINAL_MESSAGE) |
  (1 << PacketType.OPEN_EMPTY_STREAM) |
  (1 << PacketType.REQUEST) |
  (1 << PacketType.SERVER_FINISH) |
  (1 << PacketType.RESPONSE) |
  (1 << PacketType.CLIENT_ERROR) |
  (1 << PacketType.SERVER_ERROR);

/** Header size in bytes for standard (non-start, non-error) packets. */
export const COMMON_PACKET_HEADER_SIZE_BYTES = 5;
/** Header size in bytes for `ERROR_TERMINAL` packets. */
export const ERROR_PACKET_HEADER_SIZE_BYTES = 6;
/** Header size in bytes for `START` packets (includes service and method IDs). */
export const START_PACKET_HEADER_SIZE_BYTES = 13;

/** Returns `true` if `type` is a valid `pw_rpc2` wire packet type byte. */
export function isValidPacketType(type: number): boolean {
  return (
    Number.isInteger(type) &&
    type >= 0 &&
    type <= 31 &&
    ((VALID_PACKET_TYPE_MASK >>> type) & 1) === 1
  );
}

/** Returns the wire header length in bytes for the given {@link PacketType}. */
export function packetHeaderSize(type: PacketType): number {
  if ((type & PacketFlag.START) !== 0) return START_PACKET_HEADER_SIZE_BYTES;
  return (type & CLOSE_MODE_MASK) === CloseMode.ERROR_TERMINAL
    ? ERROR_PACKET_HEADER_SIZE_BYTES
    : COMMON_PACKET_HEADER_SIZE_BYTES;
}

/**
 * Which endpoint may send a {@link ProtocolError}, encoded in its top two bits.
 * Mirrors `pw::rpc2::internal::CodeOrigin`.
 */
export enum CodeOrigin {
  ANY = 0x00,
  SERVER = 0x40,
  CLIENT = 0x80,
  RESERVED = 0xc0,
}

const CODE_ORIGIN_MASK = 0xc0;

/** Wire-level 8-bit error codes carried in `CLIENT_ERROR` and `SERVER_ERROR` packets. */
export enum ProtocolError {
  NONE = 0x00,
  INTERNAL = 0x01,
  CANCELLED = 0x02,
  METHOD_TYPE_MISMATCH = 0x03,
  RECEIVED_PACKET_FOR_WRONG_ENDPOINT = 0x04,
  RECEIVED_PACKET_FOR_UNKNOWN_CALL = 0x05,
  UNKNOWN_SERVICE = 0x40,
  UNKNOWN_METHOD = 0x41,
  RECEIVED_DUPLICATE_START = 0x42,
  INVALID_REQUEST_PAYLOAD = 0x43,
  FAILED_TO_ALLOCATE_CALL = 0x44,
  FAILED_TO_ALLOCATE_CALL_RESOURCES_WHILE_RUNNING = 0x45,
  SERVICE_UNREGISTERED = 0x46,
  DROPPED_WITHOUT_RESPONSE = 0x47,
  METHOD_RETURNED_WITHOUT_FINISHING = 0x48,
}

function isDefinedError(error: number): boolean {
  return (
    Number.isInteger(error) &&
    ((error > ProtocolError.NONE &&
      error <= ProtocolError.RECEIVED_PACKET_FOR_UNKNOWN_CALL) ||
      (error >= ProtocolError.UNKNOWN_SERVICE &&
        error <= ProtocolError.METHOD_RETURNED_WITHOUT_FINISHING))
  );
}

/** Returns `true` if a client is allowed to send `error` on the wire. */
export const isClientError = (e: number): boolean =>
  isDefinedError(e) &&
  ((e & CODE_ORIGIN_MASK) === CodeOrigin.ANY ||
    (e & CODE_ORIGIN_MASK) === CodeOrigin.CLIENT);

/** Returns `true` if a server is allowed to send `error` on the wire. */
export const isServerError = (e: number): boolean =>
  isDefinedError(e) &&
  ((e & CODE_ORIGIN_MASK) === CodeOrigin.ANY ||
    (e & CODE_ORIGIN_MASK) === CodeOrigin.SERVER);

/** Maps a received wire {@link ProtocolError} to an {@link RpcStatus}. */
export function protocolErrorToRpcStatus(
  error: number,
  fromServer: boolean,
): RpcStatus {
  if (!(fromServer ? isServerError(error) : isClientError(error))) {
    return RpcStatus.PROTOCOL_ERROR;
  }
  switch (error as ProtocolError) {
    case ProtocolError.CANCELLED:
    case ProtocolError.DROPPED_WITHOUT_RESPONSE:
    case ProtocolError.METHOD_RETURNED_WITHOUT_FINISHING:
      return RpcStatus.CANCELLED;
    case ProtocolError.FAILED_TO_ALLOCATE_CALL:
      return RpcStatus.UNAVAILABLE;
    case ProtocolError.FAILED_TO_ALLOCATE_CALL_RESOURCES_WHILE_RUNNING:
    case ProtocolError.SERVICE_UNREGISTERED:
      return RpcStatus.ABORTED;
    case ProtocolError.METHOD_TYPE_MISMATCH:
    case ProtocolError.UNKNOWN_SERVICE:
    case ProtocolError.UNKNOWN_METHOD:
      return RpcStatus.UNIMPLEMENTED;
    case ProtocolError.INVALID_REQUEST_PAYLOAD:
      return RpcStatus.DATA_ERROR;
    default:
      return RpcStatus.PROTOCOL_ERROR;
  }
}

/** Initialization fields for constructing a {@link Packet}. */
export interface PacketInit {
  type: PacketType;
  callId: number;
  serviceId?: number;
  methodId?: number;
  payload?: Uint8Array;
  error?: ProtocolError | number;
}

const EMPTY = new Uint8Array(0);
const ALLOW_ZERO_ERROR = Symbol('allowZeroError');

function assertUint32(name: string, value: number): number {
  if (!Number.isInteger(value) || value < 0 || value > 0xffffffff) {
    throw new RangeError(`${name} must be a uint32, got ${value}`);
  }
  return value;
}

const makePkt = (
  type: PacketType,
  callId: number,
  payload = EMPTY,
  serviceId = 0,
  methodId = 0,
  error = 0,
  allowZeroError = false,
) => {
  const init: PacketInit & { [ALLOW_ZERO_ERROR]?: boolean } = {
    type,
    callId,
    serviceId,
    methodId,
    payload,
    error,
  };
  if (allowZeroError) {
    init[ALLOW_ZERO_ERROR] = true;
  }
  return new Packet(init);
};

/**
 * Represents a single decoded or outbound post-handshake `pw_rpc2` wire packet.
 */
export class Packet {
  readonly type: PacketType;
  readonly callId: number;
  readonly serviceId: number;
  readonly methodId: number;
  readonly payload: Uint8Array;
  readonly error: ProtocolError | number;

  constructor(init: PacketInit) {
    if (!init || !isValidPacketType(init.type)) {
      const formatted =
        typeof init?.type === 'number'
          ? `0x${init.type.toString(16)}`
          : String(init?.type);
      throw new PacketDecodeError(`Invalid type: ${formatted}`);
    }
    const isStart = (init.type & PacketFlag.START) !== 0;
    const hasPayload = (init.type & PacketFlag.HAS_PAYLOAD) !== 0;
    const isError = (init.type & CLOSE_MODE_MASK) === CloseMode.ERROR_TERMINAL;
    const rawServiceId = assertUint32('serviceId', init.serviceId ?? 0);
    const rawMethodId = assertUint32('methodId', init.methodId ?? 0);
    const rawError = init.error ?? ProtocolError.NONE;
    if (!Number.isInteger(rawError) || rawError < 0 || rawError > 0xff) {
      throw new RangeError(`error must be a uint8, got ${rawError}`);
    }
    if (!isStart && (rawServiceId !== 0 || rawMethodId !== 0)) {
      throw new RangeError(
        `Non-start packet 0x${init.type.toString(16)} cannot carry serviceId/methodId`,
      );
    }
    if (!hasPayload && init.payload && init.payload.byteLength > 0) {
      throw new RangeError(
        `Packet 0x${init.type.toString(16)} cannot carry a payload`,
      );
    }
    if (!isError && rawError !== ProtocolError.NONE) {
      throw new RangeError(
        `Non-error packet 0x${init.type.toString(16)} cannot carry an error code`,
      );
    }
    const allowZeroError = Boolean(
      (init as { [ALLOW_ZERO_ERROR]?: boolean })[ALLOW_ZERO_ERROR],
    );
    if (isError && !allowZeroError && rawError === ProtocolError.NONE) {
      throw new RangeError(
        `Error packet 0x${init.type.toString(16)} requires a non-zero ProtocolError`,
      );
    }
    this.type = init.type;
    this.callId = assertUint32('callId', init.callId);
    this.serviceId = isStart ? rawServiceId : 0;
    this.methodId = isStart ? rawMethodId : 0;
    this.payload = hasPayload ? (init.payload ?? EMPTY) : EMPTY;
    this.error = isError ? (rawError as ProtocolError) : ProtocolError.NONE;
  }

  get isServer(): boolean {
    return (this.type & PacketFlag.SERVER) !== 0;
  }
  get isClient(): boolean {
    return (this.type & PacketFlag.SERVER) === 0;
  }
  get hasPayload(): boolean {
    return (this.type & PacketFlag.HAS_PAYLOAD) !== 0;
  }
  get isStart(): boolean {
    return (this.type & PacketFlag.START) !== 0;
  }
  get closeMode(): CloseMode {
    return (this.type & CLOSE_MODE_MASK) as CloseMode;
  }
  get isStreamEnd(): boolean {
    return this.closeMode === CloseMode.STREAM_END;
  }
  get isOkTerminal(): boolean {
    return this.closeMode === CloseMode.OK_TERMINAL;
  }
  get isErrorTerminal(): boolean {
    return this.closeMode === CloseMode.ERROR_TERMINAL;
  }
  get isError(): boolean {
    return this.isErrorTerminal;
  }
  get isTerminal(): boolean {
    return this.isOkTerminal || this.isErrorTerminal;
  }
  get closesStream(): boolean {
    return this.closeMode !== CloseMode.OPEN;
  }
  get headerSize(): number {
    return packetHeaderSize(this.type);
  }
  get encodedSize(): number {
    return this.headerSize + (this.hasPayload ? this.payload.byteLength : 0);
  }

  /** Encodes this packet into a newly allocated little-endian `Uint8Array`. */
  encode(): Uint8Array {
    const out = new Uint8Array(this.encodedSize);
    const view = new DataView(out.buffer, out.byteOffset, out.byteLength);
    view.setUint32(0, this.callId, true);
    out[4] = this.type & 0xff;
    if (this.isStart) {
      view.setUint32(5, this.serviceId, true);
      view.setUint32(9, this.methodId, true);
      if (this.hasPayload && this.payload.byteLength > 0) {
        out.set(this.payload, START_PACKET_HEADER_SIZE_BYTES);
      }
    } else if (this.isErrorTerminal) {
      out[5] = this.error & 0xff;
    } else if (this.hasPayload && this.payload.byteLength > 0) {
      out.set(this.payload, COMMON_PACKET_HEADER_SIZE_BYTES);
    }
    return out;
  }

  /**
   * Decodes a wire packet from `buf`.
   *
   * Throws {@link PacketDecodeError} if the header is truncated, has an invalid
   * type byte, or includes trailing bytes on a packet without a payload.
   */
  static decode(buf: Uint8Array): Packet {
    if (buf.byteLength < COMMON_PACKET_HEADER_SIZE_BYTES) {
      throw new PacketDecodeError(`Short packet (${buf.byteLength} bytes)`);
    }
    const rawType = buf[4];
    if (!isValidPacketType(rawType)) {
      throw new PacketDecodeError(`Invalid type: 0x${rawType.toString(16)}`);
    }
    const type = rawType as PacketType;
    const hdr = packetHeaderSize(type);
    const hasPayload = (type & PacketFlag.HAS_PAYLOAD) !== 0;
    if (buf.byteLength < hdr || (!hasPayload && buf.byteLength !== hdr)) {
      throw new PacketDecodeError(`Invalid packet length ${buf.byteLength}`);
    }
    const view = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
    const callId = view.getUint32(0, true);
    const payload = hasPayload && buf.byteLength > hdr ? buf.slice(hdr) : EMPTY;
    if ((type & PacketFlag.START) !== 0) {
      return makePkt(
        type,
        callId,
        payload,
        view.getUint32(5, true),
        view.getUint32(9, true),
      );
    }
    if ((type & CLOSE_MODE_MASK) === CloseMode.ERROR_TERMINAL) {
      return makePkt(type, callId, EMPTY, 0, 0, buf[5], true);
    }
    return makePkt(type, callId, payload);
  }

  static request(c: number, s: number, m: number, p = EMPTY) {
    return makePkt(PacketType.REQUEST, c, p, s, m);
  }
  static openStream(c: number, s: number, m: number) {
    return makePkt(PacketType.OPEN_STREAM, c, EMPTY, s, m);
  }
  static openStreamWithPayload(c: number, s: number, m: number, p = EMPTY) {
    return makePkt(PacketType.OPEN_STREAM_WITH_PAYLOAD, c, p, s, m);
  }
  static openEmptyStream(c: number, s: number, m: number) {
    return makePkt(PacketType.OPEN_EMPTY_STREAM, c, EMPTY, s, m);
  }
  static response(c: number, p = EMPTY) {
    return makePkt(PacketType.RESPONSE, c, p);
  }
  static clientMessage(c: number, p = EMPTY) {
    return makePkt(PacketType.CLIENT_MESSAGE, c, p);
  }
  static serverMessage(c: number, p = EMPTY) {
    return makePkt(PacketType.SERVER_MESSAGE, c, p);
  }
  static clientFinalMessage(c: number, p = EMPTY) {
    return makePkt(PacketType.CLIENT_FINAL_MESSAGE, c, p);
  }
  static serverFinalMessage(c: number, p = EMPTY) {
    return makePkt(PacketType.SERVER_FINAL_MESSAGE, c, p);
  }
  static clientStreamEnd(c: number) {
    return makePkt(PacketType.CLIENT_STREAM_END, c);
  }
  static serverStreamEnd(c: number) {
    return makePkt(PacketType.SERVER_STREAM_END, c);
  }
  static serverFinish(c: number) {
    return makePkt(PacketType.SERVER_FINISH, c);
  }
  static clientError(c: number, err: ProtocolError | number) {
    return makePkt(PacketType.CLIENT_ERROR, c, EMPTY, 0, 0, err);
  }
  static serverError(c: number, err: ProtocolError | number) {
    return makePkt(PacketType.SERVER_ERROR, c, EMPTY, 0, 0, err);
  }
}
