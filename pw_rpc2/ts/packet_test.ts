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

import {
  CloseMode,
  CodeOrigin,
  isClientError,
  isServerError,
  isValidPacketType,
  Packet,
  PacketFlag,
  packetHeaderSize,
  PacketType,
  ProtocolError,
  protocolErrorToRpcStatus,
} from './packet';
import {
  HandshakeError,
  PacketDecodeError,
  PayloadDecodeError,
  RpcError,
  RpcStatus,
  rpcStatusName,
} from './status';

const VALID_PACKET_TYPES: readonly PacketType[] = [
  PacketType.CLIENT_MESSAGE, // 0x02
  PacketType.SERVER_MESSAGE, // 0x03
  PacketType.OPEN_STREAM, // 0x04
  PacketType.OPEN_STREAM_WITH_PAYLOAD, // 0x06
  PacketType.CLIENT_STREAM_END, // 0x08
  PacketType.SERVER_STREAM_END, // 0x09
  PacketType.CLIENT_FINAL_MESSAGE, // 0x0a
  PacketType.SERVER_FINAL_MESSAGE, // 0x0b
  PacketType.OPEN_EMPTY_STREAM, // 0x0c
  PacketType.REQUEST, // 0x0e
  PacketType.SERVER_FINISH, // 0x11
  PacketType.RESPONSE, // 0x13
  PacketType.CLIENT_ERROR, // 0x18
  PacketType.SERVER_ERROR, // 0x19
];

describe('RpcStatus & Error hierarchy', () => {
  it('maps all 14 status codes to their canonical names', () => {
    const expected: Array<[RpcStatus, string]> = [
      [RpcStatus.OK, 'OK'],
      [RpcStatus.END_OF_STREAM, 'END_OF_STREAM'],
      [RpcStatus.CANCELLED, 'CANCELLED'],
      [RpcStatus.CLOSED, 'CLOSED'],
      [RpcStatus.WRITE_CLOSED, 'WRITE_CLOSED'],
      [RpcStatus.DISCONNECTED, 'DISCONNECTED'],
      [RpcStatus.RESOURCE_EXHAUSTED, 'RESOURCE_EXHAUSTED'],
      [RpcStatus.UNAVAILABLE, 'UNAVAILABLE'],
      [RpcStatus.ABORTED, 'ABORTED'],
      [RpcStatus.UNIMPLEMENTED, 'UNIMPLEMENTED'],
      [RpcStatus.MESSAGE_TOO_LARGE, 'MESSAGE_TOO_LARGE'],
      [RpcStatus.DATA_ERROR, 'DATA_ERROR'],
      [RpcStatus.PROTOCOL_ERROR, 'PROTOCOL_ERROR'],
      [RpcStatus.DEADLINE_EXCEEDED, 'DEADLINE_EXCEEDED'],
    ];

    expect(RpcStatus.DEADLINE_EXCEEDED).toBe(13);
    for (const [code, name] of expected) {
      expect(rpcStatusName(code)).toBe(name);
    }
    expect(rpcStatusName(999 as RpcStatus)).toContain('999');
  });

  it('constructs RpcError subclasses with the expected RpcStatus', () => {
    const rpcErr = new RpcError(RpcStatus.UNAVAILABLE, 'busy');
    expect(rpcErr).toBeInstanceOf(Error);
    expect(rpcErr).toBeInstanceOf(RpcError);
    expect(rpcErr.status).toBe(RpcStatus.UNAVAILABLE);
    expect(rpcErr.message).toContain('busy');

    const pktErr = new PacketDecodeError('bad header');
    expect(pktErr).toBeInstanceOf(RpcError);
    expect(pktErr).toBeInstanceOf(PacketDecodeError);
    expect(pktErr.status).toBe(RpcStatus.PROTOCOL_ERROR);

    const payloadErr = new PayloadDecodeError('corrupt proto');
    expect(payloadErr).toBeInstanceOf(RpcError);
    expect(payloadErr).toBeInstanceOf(PayloadDecodeError);
    expect(payloadErr.status).toBe(RpcStatus.DATA_ERROR);

    const hsDefault = new HandshakeError();
    expect(hsDefault).toBeInstanceOf(RpcError);
    expect(hsDefault).toBeInstanceOf(HandshakeError);
    expect(hsDefault.status).toBe(RpcStatus.PROTOCOL_ERROR);

    const hsDisconnected = new HandshakeError(
      RpcStatus.DISCONNECTED,
      'eof during syn',
    );
    expect(hsDisconnected.status).toBe(RpcStatus.DISCONNECTED);
    expect(hsDisconnected.message).toContain('eof during syn');

    const rootCause = new Error('boom');
    const hsString = new HandshakeError('bad magic', { cause: rootCause });
    expect(hsString.status).toBe(RpcStatus.PROTOCOL_ERROR);
    expect(hsString.message).toContain('bad magic');
    expect(hsString.cause).toBe(rootCause);
  });
});

describe('PacketType & isValidPacketType', () => {
  it('validates all 256 byte values against the 14 valid PacketType values', () => {
    const validSet = new Set<number>(VALID_PACKET_TYPES);
    expect(validSet.size).toBe(14);

    for (let byte = 0; byte < 256; byte++) {
      expect(isValidPacketType(byte)).toBe(validSet.has(byte));
    }

    expect(isValidPacketType(-1)).toBe(false);
    expect(isValidPacketType(32)).toBe(false);
    expect(isValidPacketType(256)).toBe(false);
    expect(isValidPacketType(2.5)).toBe(false);
    expect(isValidPacketType(Number.NaN)).toBe(false);
    expect(isValidPacketType(Number.POSITIVE_INFINITY)).toBe(false);
  });

  it('decomposes flags and CloseMode consistently for all 14 valid packet types', () => {
    for (const type of VALID_PACKET_TYPES) {
      const isServer = (type & PacketFlag.SERVER) !== 0;
      const hasPayload = (type & PacketFlag.HAS_PAYLOAD) !== 0;
      const isStart = (type & PacketFlag.START) !== 0;
      const closeMode = (type & 0x18) as CloseMode;

      const rebuilt =
        (isServer ? PacketFlag.SERVER : 0) |
        (hasPayload ? PacketFlag.HAS_PAYLOAD : 0) |
        (isStart ? PacketFlag.START : 0) |
        closeMode;
      expect(rebuilt).toBe(type);

      if (isStart) {
        expect(packetHeaderSize(type)).toBe(13);
      } else if (closeMode === CloseMode.ERROR_TERMINAL) {
        expect(packetHeaderSize(type)).toBe(6);
      } else {
        expect(packetHeaderSize(type)).toBe(5);
      }
    }
  });
});

describe('Packet encoding and decoding', () => {
  it('encodes and decodes 13-byte start headers in little-endian order', () => {
    const payload = new Uint8Array([0xde, 0xad, 0xbe, 0xef]);
    const req = Packet.request(0x12345678, 0xabcdef01, 0x23456789, payload);

    expect(req.type).toBe(PacketType.REQUEST);
    expect(req.isStart).toBe(true);
    expect(req.hasPayload).toBe(true);
    expect(req.isServer).toBe(false);
    expect(req.isClient).toBe(true);
    expect(req.closeMode).toBe(CloseMode.STREAM_END);
    expect(req.isStreamEnd).toBe(true);
    expect(req.isTerminal).toBe(false);
    expect(req.closesStream).toBe(true);
    expect(req.headerSize).toBe(13);
    expect(req.encodedSize).toBe(17);

    const wire = req.encode();
    expect(wire).toEqual(
      new Uint8Array([
        0x78,
        0x56,
        0x34,
        0x12, // callId LE
        0x0e, // type = REQUEST
        0x01,
        0xef,
        0xcd,
        0xab, // serviceId LE
        0x89,
        0x67,
        0x45,
        0x23, // methodId LE
        0xde,
        0xad,
        0xbe,
        0xef, // payload
      ]),
    );

    const decoded = Packet.decode(wire);
    expect(decoded.type).toBe(PacketType.REQUEST);
    expect(decoded.callId).toBe(0x12345678);
    expect(decoded.serviceId).toBe(0xabcdef01);
    expect(decoded.methodId).toBe(0x23456789);
    expect(decoded.payload).toEqual(payload);
  });

  it('encodes and decodes all 4 start packet variants', () => {
    const payload = new Uint8Array([1, 2, 3]);
    const cases: Array<{
      pkt: Packet;
      expectedType: PacketType;
      expectedCloseMode: CloseMode;
      expectedHasPayload: boolean;
      expectedPayload: Uint8Array;
    }> = [
      {
        pkt: Packet.openStream(1, 2, 3),
        expectedType: PacketType.OPEN_STREAM,
        expectedCloseMode: CloseMode.OPEN,
        expectedHasPayload: false,
        expectedPayload: new Uint8Array(0),
      },
      {
        pkt: Packet.openStreamWithPayload(1, 2, 3, payload),
        expectedType: PacketType.OPEN_STREAM_WITH_PAYLOAD,
        expectedCloseMode: CloseMode.OPEN,
        expectedHasPayload: true,
        expectedPayload: payload,
      },
      {
        pkt: Packet.openEmptyStream(1, 2, 3),
        expectedType: PacketType.OPEN_EMPTY_STREAM,
        expectedCloseMode: CloseMode.STREAM_END,
        expectedHasPayload: false,
        expectedPayload: new Uint8Array(0),
      },
      {
        pkt: Packet.request(1, 2, 3, payload),
        expectedType: PacketType.REQUEST,
        expectedCloseMode: CloseMode.STREAM_END,
        expectedHasPayload: true,
        expectedPayload: payload,
      },
    ];

    for (const c of cases) {
      const encoded = c.pkt.encode();
      expect(encoded.byteLength).toBe(13 + c.expectedPayload.byteLength);
      const decoded = Packet.decode(encoded);
      expect(decoded.type).toBe(c.expectedType);
      expect(decoded.callId).toBe(1);
      expect(decoded.serviceId).toBe(2);
      expect(decoded.methodId).toBe(3);
      expect(decoded.closeMode).toBe(c.expectedCloseMode);
      expect(decoded.hasPayload).toBe(c.expectedHasPayload);
      expect(decoded.payload).toEqual(c.expectedPayload);
    }
  });

  it('encodes and decodes 5-byte standard headers in little-endian order', () => {
    const payload = new Uint8Array([0x10, 0x20]);
    const msg = Packet.clientMessage(0x12345678, payload);
    expect(msg.headerSize).toBe(5);
    expect(msg.encodedSize).toBe(7);
    expect(msg.encode()).toEqual(
      new Uint8Array([0x78, 0x56, 0x34, 0x12, 0x02, 0x10, 0x20]),
    );

    const standardCases: Array<{
      pkt: Packet;
      expectedType: PacketType;
      isServer: boolean;
      hasPayload: boolean;
      closeMode: CloseMode;
      payload: Uint8Array;
    }> = [
      {
        pkt: Packet.clientMessage(42, payload),
        expectedType: PacketType.CLIENT_MESSAGE,
        isServer: false,
        hasPayload: true,
        closeMode: CloseMode.OPEN,
        payload,
      },
      {
        pkt: Packet.serverMessage(42, payload),
        expectedType: PacketType.SERVER_MESSAGE,
        isServer: true,
        hasPayload: true,
        closeMode: CloseMode.OPEN,
        payload,
      },
      {
        pkt: Packet.clientStreamEnd(42),
        expectedType: PacketType.CLIENT_STREAM_END,
        isServer: false,
        hasPayload: false,
        closeMode: CloseMode.STREAM_END,
        payload: new Uint8Array(0),
      },
      {
        pkt: Packet.serverStreamEnd(42),
        expectedType: PacketType.SERVER_STREAM_END,
        isServer: true,
        hasPayload: false,
        closeMode: CloseMode.STREAM_END,
        payload: new Uint8Array(0),
      },
      {
        pkt: Packet.clientFinalMessage(42, payload),
        expectedType: PacketType.CLIENT_FINAL_MESSAGE,
        isServer: false,
        hasPayload: true,
        closeMode: CloseMode.STREAM_END,
        payload,
      },
      {
        pkt: Packet.serverFinalMessage(42, payload),
        expectedType: PacketType.SERVER_FINAL_MESSAGE,
        isServer: true,
        hasPayload: true,
        closeMode: CloseMode.STREAM_END,
        payload,
      },
      {
        pkt: Packet.serverFinish(42),
        expectedType: PacketType.SERVER_FINISH,
        isServer: true,
        hasPayload: false,
        closeMode: CloseMode.OK_TERMINAL,
        payload: new Uint8Array(0),
      },
      {
        pkt: Packet.response(42, payload),
        expectedType: PacketType.RESPONSE,
        isServer: true,
        hasPayload: true,
        closeMode: CloseMode.OK_TERMINAL,
        payload,
      },
    ];

    for (const c of standardCases) {
      const encoded = c.pkt.encode();
      expect(encoded.byteLength).toBe(5 + c.payload.byteLength);
      const decoded = Packet.decode(encoded);
      expect(decoded.type).toBe(c.expectedType);
      expect(decoded.callId).toBe(42);
      expect(decoded.isServer).toBe(c.isServer);
      expect(decoded.hasPayload).toBe(c.hasPayload);
      expect(decoded.closeMode).toBe(c.closeMode);
      expect(decoded.payload).toEqual(c.payload);
    }
  });

  it('encodes and decodes 6-byte error headers in little-endian order', () => {
    const clientErr = Packet.clientError(0x12345678, ProtocolError.CANCELLED);
    expect(clientErr.type).toBe(PacketType.CLIENT_ERROR);
    expect(clientErr.isErrorTerminal).toBe(true);
    expect(clientErr.isTerminal).toBe(true);
    expect(clientErr.hasPayload).toBe(false);
    expect(clientErr.headerSize).toBe(6);
    expect(clientErr.encodedSize).toBe(6);

    const clientWire = clientErr.encode();
    expect(clientWire).toEqual(
      new Uint8Array([0x78, 0x56, 0x34, 0x12, 0x18, ProtocolError.CANCELLED]),
    );
    const decodedClientErr = Packet.decode(clientWire);
    expect(decodedClientErr.type).toBe(PacketType.CLIENT_ERROR);
    expect(decodedClientErr.callId).toBe(0x12345678);
    expect(decodedClientErr.error).toBe(ProtocolError.CANCELLED);

    const serverErr = Packet.serverError(
      0x89abcdef,
      ProtocolError.UNKNOWN_METHOD,
    );
    const serverWire = serverErr.encode();
    expect(serverWire).toEqual(
      new Uint8Array([
        0xef,
        0xcd,
        0xab,
        0x89,
        0x19,
        ProtocolError.UNKNOWN_METHOD,
      ]),
    );
    const decodedServerErr = Packet.decode(serverWire);
    expect(decodedServerErr.type).toBe(PacketType.SERVER_ERROR);
    expect(decodedServerErr.callId).toBe(0x89abcdef);
    expect(decodedServerErr.error).toBe(ProtocolError.UNKNOWN_METHOD);
  });

  it('preserves zero-length payloads on HAS_PAYLOAD packets', () => {
    const emptyPayloads = [
      Packet.request(10, 20, 30),
      Packet.openStreamWithPayload(10, 20, 30),
      Packet.clientMessage(10),
      Packet.serverMessage(10),
      Packet.clientFinalMessage(10),
      Packet.serverFinalMessage(10),
      Packet.response(10),
    ];

    for (const pkt of emptyPayloads) {
      expect(pkt.hasPayload).toBe(true);
      expect(pkt.payload.byteLength).toBe(0);
      const wire = pkt.encode();
      expect(wire.byteLength).toBe(pkt.headerSize);
      const decoded = Packet.decode(wire);
      expect(decoded.type).toBe(pkt.type);
      expect(decoded.hasPayload).toBe(true);
      expect(decoded.payload.byteLength).toBe(0);
    }
  });

  it('decodes packets from subarrays with non-zero byteOffset', () => {
    const pkt = Packet.request(
      0x01020304,
      0x05060708,
      0x090a0b0c,
      new Uint8Array([0xaa, 0xbb]),
    );
    const wire = pkt.encode();
    expect(wire.byteLength).toBe(15);

    const backing = new Uint8Array(32).fill(0xff);
    backing.set(wire, 4);
    const decoded = Packet.decode(backing.subarray(4, 19));
    expect(decoded.callId).toBe(0x01020304);
    expect(decoded.serviceId).toBe(0x05060708);
    expect(decoded.methodId).toBe(0x090a0b0c);
    expect(decoded.payload).toEqual(new Uint8Array([0xaa, 0xbb]));
    // Mutating the backing buffer must not affect the decoded payload.
    backing.fill(0);
    expect(decoded.payload).toEqual(new Uint8Array([0xaa, 0xbb]));
  });

  it('validates Packet constructor fields and invariants', () => {
    expect(
      () => new Packet({ type: undefined as unknown as PacketType, callId: 1 }),
    ).toThrow(PacketDecodeError);
    expect(
      () => new Packet({ type: PacketType.CLIENT_ERROR, callId: 1 }),
    ).toThrow(RangeError);
    expect(
      () => new Packet({ type: PacketType.SERVER_FINISH, callId: -1 }),
    ).toThrow(RangeError);
    expect(
      () =>
        new Packet({
          type: PacketType.SERVER_FINISH,
          callId: 1,
          serviceId: 2,
        }),
    ).toThrow(RangeError);
    expect(
      () =>
        new Packet({
          type: PacketType.SERVER_FINISH,
          callId: 1,
          payload: new Uint8Array([1]),
        }),
    ).toThrow(RangeError);
    // Decoded packets still accept 0x00 (NONE) on the wire.
    const wireNone = new Uint8Array([1, 0, 0, 0, PacketType.CLIENT_ERROR, 0]);
    expect(Packet.decode(wireNone).error).toBe(ProtocolError.NONE);
  });

  it('throws PacketDecodeError on truncated buffers, invalid type bytes, and trailing bytes on control packets', () => {
    // Buffers shorter than common 5-byte header:
    for (let len = 0; len < 5; len++) {
      expect(() => Packet.decode(new Uint8Array(len))).toThrow(
        PacketDecodeError,
      );
    }

    // All invalid type bytes:
    const validSet = new Set<number>(VALID_PACKET_TYPES);
    for (let byte = 0; byte < 256; byte++) {
      if (validSet.has(byte)) {
        continue;
      }
      const buf = new Uint8Array(16);
      buf[4] = byte;
      expect(() => Packet.decode(buf)).toThrow(PacketDecodeError);
    }

    // Truncated start packets (5..12 bytes):
    for (const startType of [
      PacketType.OPEN_STREAM,
      PacketType.OPEN_STREAM_WITH_PAYLOAD,
      PacketType.OPEN_EMPTY_STREAM,
      PacketType.REQUEST,
    ]) {
      for (let len = 5; len < 13; len++) {
        const buf = new Uint8Array(len);
        buf[4] = startType;
        expect(() => Packet.decode(buf)).toThrow(PacketDecodeError);
      }
    }

    // Truncated error packets (5 bytes):
    for (const errType of [PacketType.CLIENT_ERROR, PacketType.SERVER_ERROR]) {
      const buf = new Uint8Array(5);
      buf[4] = errType;
      expect(() => Packet.decode(buf)).toThrow(PacketDecodeError);
    }

    // Trailing bytes on packets without HAS_PAYLOAD:
    const controlTypes: PacketType[] = [
      PacketType.OPEN_STREAM,
      PacketType.CLIENT_STREAM_END,
      PacketType.SERVER_STREAM_END,
      PacketType.OPEN_EMPTY_STREAM,
      PacketType.SERVER_FINISH,
      PacketType.CLIENT_ERROR,
      PacketType.SERVER_ERROR,
    ];
    for (const ctrlType of controlTypes) {
      const size = packetHeaderSize(ctrlType);
      const buf = new Uint8Array(size + 1);
      buf[4] = ctrlType;
      expect(() => Packet.decode(buf)).toThrow(PacketDecodeError);
    }
  });
});

describe('ProtocolError and protocolErrorToRpcStatus', () => {
  it('validates sender origin bits and maps all 15 defined + undefined ProtocolError codes', () => {
    expect(CodeOrigin.ANY).toBe(0x00);
    expect(CodeOrigin.SERVER).toBe(0x40);
    expect(CodeOrigin.CLIENT).toBe(0x80);
    expect(CodeOrigin.RESERVED).toBe(0xc0);

    // 0x00 NONE is never valid on the wire.
    expect(isClientError(ProtocolError.NONE)).toBe(false);
    expect(isServerError(ProtocolError.NONE)).toBe(false);
    expect(protocolErrorToRpcStatus(ProtocolError.NONE, false)).toBe(
      RpcStatus.PROTOCOL_ERROR,
    );
    expect(protocolErrorToRpcStatus(ProtocolError.NONE, true)).toBe(
      RpcStatus.PROTOCOL_ERROR,
    );

    // Either-endpoint codes (0x01..0x05):
    const eitherCases: Array<[ProtocolError, RpcStatus]> = [
      [ProtocolError.INTERNAL, RpcStatus.PROTOCOL_ERROR],
      [ProtocolError.CANCELLED, RpcStatus.CANCELLED],
      [ProtocolError.METHOD_TYPE_MISMATCH, RpcStatus.UNIMPLEMENTED],
      [
        ProtocolError.RECEIVED_PACKET_FOR_WRONG_ENDPOINT,
        RpcStatus.PROTOCOL_ERROR,
      ],
      [
        ProtocolError.RECEIVED_PACKET_FOR_UNKNOWN_CALL,
        RpcStatus.PROTOCOL_ERROR,
      ],
    ];
    for (const [code, expectedStatus] of eitherCases) {
      expect(isClientError(code)).toBe(true);
      expect(isServerError(code)).toBe(true);
      expect(protocolErrorToRpcStatus(code, false)).toBe(expectedStatus);
      expect(protocolErrorToRpcStatus(code, true)).toBe(expectedStatus);
    }

    // Server-only codes (0x40..0x48):
    const serverOnlyCases: Array<[ProtocolError, RpcStatus]> = [
      [ProtocolError.UNKNOWN_SERVICE, RpcStatus.UNIMPLEMENTED],
      [ProtocolError.UNKNOWN_METHOD, RpcStatus.UNIMPLEMENTED],
      [ProtocolError.RECEIVED_DUPLICATE_START, RpcStatus.PROTOCOL_ERROR],
      [ProtocolError.INVALID_REQUEST_PAYLOAD, RpcStatus.DATA_ERROR],
      [ProtocolError.FAILED_TO_ALLOCATE_CALL, RpcStatus.UNAVAILABLE],
      [
        ProtocolError.FAILED_TO_ALLOCATE_CALL_RESOURCES_WHILE_RUNNING,
        RpcStatus.ABORTED,
      ],
      [ProtocolError.SERVICE_UNREGISTERED, RpcStatus.ABORTED],
      [ProtocolError.DROPPED_WITHOUT_RESPONSE, RpcStatus.CANCELLED],
      [ProtocolError.METHOD_RETURNED_WITHOUT_FINISHING, RpcStatus.CANCELLED],
    ];
    for (const [code, expectedStatus] of serverOnlyCases) {
      expect(isServerError(code)).toBe(true);
      expect(isClientError(code)).toBe(false);
      // Valid when sent by server:
      expect(protocolErrorToRpcStatus(code, true)).toBe(expectedStatus);
      // Protocol violation when sent by client:
      expect(protocolErrorToRpcStatus(code, false)).toBe(
        RpcStatus.PROTOCOL_ERROR,
      );
    }

    // Unassigned & reserved codes across all bands (0x06..0x3f, 0x49..0x7f, 0x80..0xbf, 0xc0..0xff):
    for (let code = 0; code <= 0xff; code++) {
      const isDefinedEither = code >= 0x01 && code <= 0x05;
      const isDefinedServer = code >= 0x40 && code <= 0x48;
      if (!isDefinedEither && !isDefinedServer) {
        expect(isClientError(code)).toBe(false);
        expect(isServerError(code)).toBe(false);
        expect(protocolErrorToRpcStatus(code, false)).toBe(
          RpcStatus.PROTOCOL_ERROR,
        );
        expect(protocolErrorToRpcStatus(code, true)).toBe(
          RpcStatus.PROTOCOL_ERROR,
        );
      }
    }

    // Out-of-range / non-integer values:
    expect(protocolErrorToRpcStatus(-1, true)).toBe(RpcStatus.PROTOCOL_ERROR);
    expect(protocolErrorToRpcStatus(256, true)).toBe(RpcStatus.PROTOCOL_ERROR);
    expect(protocolErrorToRpcStatus(1.5, false)).toBe(RpcStatus.PROTOCOL_ERROR);
  });
});
