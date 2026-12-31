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

import { ForwardingSocketPair } from 'pigweedjs/pw_transport';

import {
  HANDSHAKE_MAGIC,
  HANDSHAKE_WIRE_SIZE_BYTES,
  HandshakePacket,
  HandshakeType,
  performClientHandshake,
  performServerHandshake,
  PROTOCOL_VERSION,
} from './handshake';
import { HandshakeError, RpcStatus } from './status';

function encodeExtendedHandshake(
  type: HandshakeType,
  version: number,
  reserved: number,
  trailingBytes: number[],
): Uint8Array {
  const base = HandshakePacket.encode(type, version, reserved);
  const out = new Uint8Array(base.byteLength + trailingBytes.length);
  out.set(base, 0);
  out.set(trailingBytes, base.byteLength);
  return out;
}

describe('HandshakePacket', () => {
  it('encodes 8-byte little-endian PRPC packet and decodes version and type', () => {
    expect(HANDSHAKE_MAGIC).toBe(0x43505250);
    expect(PROTOCOL_VERSION).toBe(1);
    expect(HANDSHAKE_WIRE_SIZE_BYTES).toBe(8);

    const syn = HandshakePacket.encode(HandshakeType.SYN);
    expect(syn).toEqual(
      new Uint8Array([0x50, 0x52, 0x50, 0x43, 0x01, 0x01, 0x00, 0x00]),
    );
    expect(HandshakePacket.decode(syn)).toEqual({
      version: 1,
      type: HandshakeType.SYN,
    });

    const synAck = HandshakePacket.encode(HandshakeType.SYN_ACK, 3, 0x1234);
    expect(synAck).toEqual(
      new Uint8Array([0x50, 0x52, 0x50, 0x43, 0x03, 0x02, 0x34, 0x12]),
    );
    expect(HandshakePacket.decode(synAck)).toEqual({
      version: 3,
      type: HandshakeType.SYN_ACK,
    });

    const ackInstance = new HandshakePacket(HandshakeType.ACK, 2);
    expect(HandshakePacket.decode(ackInstance.encode())).toEqual({
      version: 2,
      type: HandshakeType.ACK,
    });
  });

  it('ignores non-zero reserved field and trailing bytes past byte 7', () => {
    const extended = encodeExtendedHandshake(
      HandshakeType.SYN,
      2,
      0x5aa5,
      [0xee, 0xff, 0x11, 0x22],
    );
    expect(extended.byteLength).toBe(12);
    expect(HandshakePacket.decode(extended)).toEqual({
      version: 2,
      type: HandshakeType.SYN,
    });

    // Also test decoding from a subarray with a non-zero byteOffset:
    const padded = new Uint8Array(20);
    padded.set(extended, 3);
    expect(HandshakePacket.decode(padded.subarray(3, 15))).toEqual({
      version: 2,
      type: HandshakeType.SYN,
    });
  });

  it('rejects packets shorter than 8 bytes, bad magic, version 0, and invalid type', () => {
    // Shorter than 8 bytes:
    for (let len = 0; len < 8; len++) {
      expect(() => HandshakePacket.decode(new Uint8Array(len))).toThrow(
        HandshakeError,
      );
    }

    // Bad magic:
    const badMagic = HandshakePacket.encode(HandshakeType.SYN, 1);
    badMagic[0] ^= 0xff;
    try {
      HandshakePacket.decode(badMagic);
      fail('Expected HandshakeError');
    } catch (err) {
      expect(err).toBeInstanceOf(HandshakeError);
      expect((err as HandshakeError).status).toBe(RpcStatus.PROTOCOL_ERROR);
    }

    // Version 0:
    const versionZero = HandshakePacket.encode(HandshakeType.SYN, 0);
    expect(() => HandshakePacket.decode(versionZero)).toThrow(HandshakeError);

    // Invalid types:
    for (const invalidType of [0, 4, 5, 0xff]) {
      const badType = HandshakePacket.encode(HandshakeType.SYN, 1);
      badType[5] = invalidType;
      expect(() => HandshakePacket.decode(badType)).toThrow(HandshakeError);
    }
  });
});

describe('performClientHandshake and performServerHandshake', () => {
  it('completes a normal v1 3-way handshake over ForwardingSocketPair', async () => {
    const pair = new ForwardingSocketPair();
    const [clientVer, serverVer] = await Promise.all([
      performClientHandshake(pair.first),
      performServerHandshake(pair.second),
    ]);

    expect(clientVer).toBe(1);
    expect(serverVer).toBe(1);
    expect(pair.first.isOpen).toBe(true);
    expect(pair.second.isOpen).toBe(true);
    await pair.close();
  });

  it('negotiates the minimum version across v2/v1, v1/v2, and v3/v2 peers', async () => {
    // v2 client vs v1 server -> 1
    {
      const pair = new ForwardingSocketPair();
      const [cVer, sVer] = await Promise.all([
        performClientHandshake(pair.first, { localMaxVersion: 2 }),
        performServerHandshake(pair.second, { localMaxVersion: 1 }),
      ]);
      expect(cVer).toBe(1);
      expect(sVer).toBe(1);
      await pair.close();
    }

    // v1 client vs v2 server -> 1
    {
      const pair = new ForwardingSocketPair();
      const [cVer, sVer] = await Promise.all([
        performClientHandshake(pair.first, { localMaxVersion: 1 }),
        performServerHandshake(pair.second, { localMaxVersion: 2 }),
      ]);
      expect(cVer).toBe(1);
      expect(sVer).toBe(1);
      await pair.close();
    }

    // v3 client vs v2 server -> 2
    {
      const pair = new ForwardingSocketPair();
      const [cVer, sVer] = await Promise.all([
        performClientHandshake(pair.first, { localMaxVersion: 3 }),
        performServerHandshake(pair.second, { localMaxVersion: 2 }),
      ]);
      expect(cVer).toBe(2);
      expect(sVer).toBe(2);
      await pair.close();
    }
  });

  it('accepts extended (>8 byte) handshake packets with non-zero reserved fields', async () => {
    // Server receiving extended SYN and ACK:
    {
      const pair = new ForwardingSocketPair();
      const serverPromise = performServerHandshake(pair.second, {
        localMaxVersion: 1,
      });

      await pair.first.write(
        encodeExtendedHandshake(HandshakeType.SYN, 2, 0xa55a, [1, 2, 3, 4]),
      );
      const synAckBytes = await pair.first.read();
      expect(synAckBytes).not.toBeNull();
      expect(HandshakePacket.decode(synAckBytes!)).toEqual({
        version: 1,
        type: HandshakeType.SYN_ACK,
      });

      await pair.first.write(
        encodeExtendedHandshake(HandshakeType.ACK, 1, 0xffff, [9, 9]),
      );
      expect(await serverPromise).toBe(1);
      await pair.close();
    }

    // Client receiving extended SYN_ACK:
    {
      const pair = new ForwardingSocketPair();
      const clientPromise = performClientHandshake(pair.first, {
        localMaxVersion: 1,
      });

      const synBytes = await pair.second.read();
      expect(synBytes).not.toBeNull();
      expect(HandshakePacket.decode(synBytes!)).toEqual({
        version: 1,
        type: HandshakeType.SYN,
      });

      await pair.second.write(
        encodeExtendedHandshake(HandshakeType.SYN_ACK, 1, 0x1234, [5, 6, 7]),
      );
      expect(await clientPromise).toBe(1);

      const ackBytes = await pair.second.read();
      expect(ackBytes).not.toBeNull();
      expect(HandshakePacket.decode(ackBytes!)).toEqual({
        version: 1,
        type: HandshakeType.ACK,
      });
      await pair.close();
    }
  });

  it('closes the socket and throws PROTOCOL_ERROR on bad magic, version 0, or unexpected type', async () => {
    // Server receives bad magic in SYN:
    {
      const pair = new ForwardingSocketPair();
      const serverPromise = performServerHandshake(pair.second);
      const badSyn = HandshakePacket.encode(HandshakeType.SYN, 1);
      badSyn[0] = 0x00;
      await pair.first.write(badSyn);

      await expect(serverPromise).rejects.toMatchObject({
        status: RpcStatus.PROTOCOL_ERROR,
      });
      expect(pair.second.isClosed).toBe(true);
    }

    // Server receives SYN_ACK instead of SYN:
    {
      const pair = new ForwardingSocketPair();
      const serverPromise = performServerHandshake(pair.second);
      await pair.first.write(HandshakePacket.encode(HandshakeType.SYN_ACK, 1));

      await expect(serverPromise).rejects.toMatchObject({
        status: RpcStatus.PROTOCOL_ERROR,
      });
      expect(pair.second.isClosed).toBe(true);
    }

    // Client receives SYN instead of SYN_ACK:
    {
      const pair = new ForwardingSocketPair();
      const clientPromise = performClientHandshake(pair.first);
      await pair.second.read(); // read SYN
      await pair.second.write(HandshakePacket.encode(HandshakeType.SYN, 1));

      await expect(clientPromise).rejects.toMatchObject({
        status: RpcStatus.PROTOCOL_ERROR,
      });
      expect(pair.first.isClosed).toBe(true);
    }

    // Client receives version 0 in SYN_ACK:
    {
      const pair = new ForwardingSocketPair();
      const clientPromise = performClientHandshake(pair.first);
      await pair.second.read(); // read SYN
      await pair.second.write(HandshakePacket.encode(HandshakeType.SYN_ACK, 0));

      await expect(clientPromise).rejects.toMatchObject({
        status: RpcStatus.PROTOCOL_ERROR,
      });
      expect(pair.first.isClosed).toBe(true);
    }
  });

  it('rejects SYN_ACK with version higher than client max version and closes socket', async () => {
    const pair = new ForwardingSocketPair();
    const clientPromise = performClientHandshake(pair.first, {
      localMaxVersion: 1,
    });

    const syn = await pair.second.read();
    expect(syn).not.toBeNull();
    await pair.second.write(HandshakePacket.encode(HandshakeType.SYN_ACK, 2));

    await expect(clientPromise).rejects.toMatchObject({
      status: RpcStatus.PROTOCOL_ERROR,
    });
    expect(pair.first.isClosed).toBe(true);
  });

  it('rejects ACK with version different from negotiated version and closes socket', async () => {
    const pair = new ForwardingSocketPair();
    const serverPromise = performServerHandshake(pair.second, {
      localMaxVersion: 1,
    });

    await pair.first.write(HandshakePacket.encode(HandshakeType.SYN, 2));
    const synAck = await pair.first.read();
    expect(HandshakePacket.decode(synAck!).version).toBe(1);

    // Client sends ACK with version 2 instead of negotiated version 1:
    await pair.first.write(HandshakePacket.encode(HandshakeType.ACK, 2));

    await expect(serverPromise).rejects.toMatchObject({
      status: RpcStatus.PROTOCOL_ERROR,
    });
    expect(pair.second.isClosed).toBe(true);
  });

  it('throws HandshakeError(DISCONNECTED) when socket closes at any stage of handshake', async () => {
    // 1. Socket already closed before client handshake starts:
    {
      const pair = new ForwardingSocketPair();
      await pair.close();
      await expect(performClientHandshake(pair.first)).rejects.toMatchObject({
        status: RpcStatus.DISCONNECTED,
      });
    }

    // 2. Peer closes after client sends SYN (before SYN_ACK):
    {
      const pair = new ForwardingSocketPair();
      const clientPromise = performClientHandshake(pair.first);
      const syn = await pair.second.read();
      expect(syn).not.toBeNull();
      await pair.second.close();

      await expect(clientPromise).rejects.toMatchObject({
        status: RpcStatus.DISCONNECTED,
      });
      expect(pair.first.isClosed).toBe(true);
    }

    // 3. Peer closes before sending SYN to server:
    {
      const pair = new ForwardingSocketPair();
      const serverPromise = performServerHandshake(pair.second);
      await pair.first.close();

      await expect(serverPromise).rejects.toMatchObject({
        status: RpcStatus.DISCONNECTED,
      });
      expect(pair.second.isClosed).toBe(true);
    }

    // 4. Peer closes after receiving SYN_ACK without sending ACK:
    {
      const pair = new ForwardingSocketPair();
      const serverPromise = performServerHandshake(pair.second);
      await pair.first.write(HandshakePacket.encode(HandshakeType.SYN, 1));
      const synAck = await pair.first.read();
      expect(synAck).not.toBeNull();
      await pair.first.close();

      await expect(serverPromise).rejects.toMatchObject({
        status: RpcStatus.DISCONNECTED,
      });
      expect(pair.second.isClosed).toBe(true);
    }
  });

  it('validates localMaxVersion with RangeError before touching socket and preserves cause on wrapped errors', async () => {
    const pair = new ForwardingSocketPair();
    try {
      for (const badVersion of [0, -1, 256, 0x10000, 1.5, NaN]) {
        await expect(
          performClientHandshake(pair.first, { localMaxVersion: badVersion }),
        ).rejects.toThrow(RangeError);
        await expect(
          performServerHandshake(pair.second, { localMaxVersion: badVersion }),
        ).rejects.toThrow(RangeError);
      }
      for (const badTimeout of [
        -1,
        -0.5,
        NaN,
        Number.NEGATIVE_INFINITY,
        0x80000000,
        Number.MAX_SAFE_INTEGER,
      ]) {
        await expect(
          performClientHandshake(pair.first, {
            handshakeTimeoutMs: badTimeout,
          }),
        ).rejects.toThrow(RangeError);
      }
      // Socket must remain open since validation happened before touching the socket:
      expect(pair.first.isOpen).toBe(true);
      expect(pair.second.isOpen).toBe(true);

      // Underlying socket read error is wrapped in HandshakeError with cause preserved,
      // and a failing socket.close() does not mask the handshake error:
      const rootCause = new Error('transport read boom');
      const fakeSocket: any = {
        write: () => Promise.resolve(true),
        read: () => Promise.reject(rootCause),
        close: () => Promise.reject(new Error('close boom')),
      };
      try {
        await performClientHandshake(fakeSocket);
        fail('Expected HandshakeError');
      } catch (err) {
        expect(err).toBeInstanceOf(HandshakeError);
        expect((err as HandshakeError).cause).toBe(rootCause);
      }
    } finally {
      await pair.close();
    }
  });

  it('times out with DEADLINE_EXCEEDED and closes socket when peer stalls', async () => {
    const pair = new ForwardingSocketPair();
    try {
      await expect(
        performClientHandshake(pair.first, { handshakeTimeoutMs: 25 }),
      ).rejects.toMatchObject({ status: RpcStatus.DEADLINE_EXCEEDED });
      expect(pair.first.isClosed).toBe(true);
    } finally {
      await pair.close();
    }
  });

  it('rejects immediately without sending SYN on a pre-aborted signal', async () => {
    const pair = new ForwardingSocketPair();
    const controller = new AbortController();
    controller.abort(new Error('already cancelled'));
    try {
      await expect(
        performClientHandshake(pair.first, { signal: controller.signal }),
      ).rejects.toMatchObject({ status: RpcStatus.CANCELLED });
      expect(pair.first.isClosed).toBe(true);
      expect(await pair.second.read()).toBeNull();
    } finally {
      await pair.close();
    }
  });

  it('aborts an in-flight handshake with CANCELLED and closes socket', async () => {
    const pair = new ForwardingSocketPair();
    const controller = new AbortController();
    try {
      const promise = performClientHandshake(pair.first, {
        handshakeTimeoutMs: 5000,
        signal: controller.signal,
      });
      // Wait for SYN so the client is parked awaiting SYN_ACK.
      expect(await pair.second.read()).not.toBeNull();
      controller.abort();
      await expect(promise).rejects.toMatchObject({
        status: RpcStatus.CANCELLED,
      });
      expect(pair.first.isClosed).toBe(true);
    } finally {
      await pair.close();
    }
  });

  it('supports handshakeTimeoutMs: Infinity and does not close socket after completion', async () => {
    const pair = new ForwardingSocketPair();
    const controller = new AbortController();
    try {
      const [cVer, sVer] = await Promise.all([
        performClientHandshake(pair.first, {
          handshakeTimeoutMs: Number.POSITIVE_INFINITY,
          signal: controller.signal,
        }),
        performServerHandshake(pair.second, { handshakeTimeoutMs: 25 }),
      ]);
      expect(cVer).toBe(1);
      expect(sVer).toBe(1);
      controller.abort();
      await new Promise((r) => setTimeout(r, 40));
      expect(pair.first.isOpen).toBe(true);
      expect(pair.second.isOpen).toBe(true);
    } finally {
      await pair.close();
    }
  });

  it('forwards AbortSignal to a pending socket.write() and cancels cleanly', async () => {
    const controller = new AbortController();
    let forwardedSignal: AbortSignal | undefined;
    let closed = false;
    const fakeSocket: any = {
      write: (_data: Uint8Array, signal?: AbortSignal) => {
        forwardedSignal = signal;
        return new Promise<boolean>((_resolve, reject) => {
          signal?.addEventListener('abort', () => reject(signal.reason), {
            once: true,
          });
        });
      },
      read: () => Promise.resolve(null),
      close: async () => {
        closed = true;
      },
    };
    const promise = performClientHandshake(fakeSocket, {
      handshakeTimeoutMs: 5000,
      signal: controller.signal,
    });
    expect(forwardedSignal).toBeDefined();
    expect(forwardedSignal?.aborted).toBe(false);
    controller.abort();
    expect(forwardedSignal?.aborted).toBe(true);
    await expect(promise).rejects.toMatchObject({
      status: RpcStatus.CANCELLED,
    });
    expect(closed).toBe(true);
  });
});
