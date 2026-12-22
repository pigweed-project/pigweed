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

import { ReliableSocket, SocketState } from './socket';

class MockLoopbackSocket extends ReliableSocket {
  private readonly readQueue: Uint8Array[] = [];
  readonly committedPayloads: Uint8Array[] = [];
  private inFlightWrites = 0;
  private maxConcurrentWrites: number;
  private failWrites = false;
  private manualCloseCompletion = false;

  constructor(
    maxWriteSize = 1500,
    maxReadSize = maxWriteSize,
    maxConcurrentWrites = 1,
  ) {
    super(maxWriteSize, maxReadSize);
    this.maxConcurrentWrites = maxConcurrentWrites;
  }

  setMaxConcurrentWrites(limit: number): void {
    this.maxConcurrentWrites = limit;
    this.wakeAllWriters();
  }

  setFailWrites(fail: boolean): void {
    this.failWrites = fail;
  }

  setManualCloseCompletion(manual: boolean): void {
    this.manualCloseCompletion = manual;
  }

  enqueueInbound(data: Uint8Array): void {
    this.readQueue.push(data);
    this.wakeReader();
  }

  consumeWriteSlot(): void {
    this.inFlightWrites += 1;
  }

  releaseOneWriteSlot(): void {
    if (this.inFlightWrites > 0) {
      this.inFlightWrites -= 1;
    }
    this.wakeOneWriter();
  }

  simulateClose(): void {
    this.readQueue.length = 0;
    this.markClosed();
  }

  protected override doRead(): Uint8Array | null {
    if (this.readQueue.length === 0) {
      return null;
    }
    return this.readQueue.shift()!;
  }

  protected override doTryWrite(data: Uint8Array): boolean | null {
    if (!this.isOpen || this.failWrites) {
      return false;
    }
    if (this.inFlightWrites >= this.maxConcurrentWrites) {
      return null;
    }
    const copy = data.slice();
    this.committedPayloads.push(copy);
    this.readQueue.push(copy);
    this.wakeReader();
    return true;
  }

  protected override doClose(): void {
    if (!this.manualCloseCompletion) {
      this.readQueue.length = 0;
      this.markClosed();
    }
  }
}

describe('Socket & ReliableSocket', () => {
  it('reports max message sizes when open and 0 when closed', async () => {
    const sock = new MockLoopbackSocket(128, 256);
    expect(sock.state).toBe(SocketState.OPEN);
    expect(sock.isOpen).toBe(true);
    expect(sock.isClosed).toBe(false);
    expect(sock.maxWriteMessageSizeBytes).toBe(128);
    expect(sock.maxReadMessageSizeBytes).toBe(256);

    await sock.close();
    expect(sock.state).toBe(SocketState.CLOSED);
    expect(sock.isOpen).toBe(false);
    expect(sock.isClosed).toBe(true);
    expect(sock.maxWriteMessageSizeBytes).toBe(0);
    expect(sock.maxReadMessageSizeBytes).toBe(0);
  });

  it('rejects oversized writes with RangeError', async () => {
    const sock = new MockLoopbackSocket(32);
    await expect(sock.write(new Uint8Array(33))).rejects.toThrow(RangeError);
  });

  it('rejects concurrent read() calls while a read is already pending', async () => {
    const sock = new MockLoopbackSocket(64);
    const firstRead = sock.read();
    await expect(sock.read()).rejects.toThrow(/already pending/i);

    sock.enqueueInbound(new Uint8Array([42]));
    await expect(firstRead).resolves.toEqual(new Uint8Array([42]));

    // Subsequent read works once the first settles.
    sock.enqueueInbound(new Uint8Array([99]));
    await expect(sock.read()).resolves.toEqual(new Uint8Array([99]));
  });

  it('distinguishes zero-length datagram Uint8Array(0) from closed socket null', async () => {
    const sock = new MockLoopbackSocket(64);
    expect(await sock.write(new Uint8Array(0))).toBe(true);

    const emptyMsg = await sock.read();
    expect(emptyMsg).not.toBeNull();
    expect(emptyMsg!.byteLength).toBe(0);

    await sock.close();
    const eof = await sock.read();
    expect(eof).toBeNull();
  });

  it('enforces strict FIFO fairness across backpressured writes and supports AbortSignal', async () => {
    const sock = new MockLoopbackSocket(64, 64, 1);

    // Pre-aborted signal rejects immediately without writing.
    const preAborted = new AbortController();
    preAborted.abort(new Error('pre-aborted'));
    await expect(
      sock.write(new Uint8Array([0]), preAborted.signal),
    ).rejects.toThrow(/pre-aborted/);
    expect(sock.committedPayloads).toHaveLength(0);

    // Block write capacity so subsequent writes queue.
    sock.consumeWriteSlot();

    const order: number[] = [];
    const p1 = sock.write(new Uint8Array([1])).then((ok) => {
      order.push(1);
      return ok;
    });
    const controller = new AbortController();
    const pAborted = sock.write(new Uint8Array([2]), controller.signal);
    const p3 = sock.write(new Uint8Array([3])).then((ok) => {
      order.push(3);
      return ok;
    });

    controller.abort(new Error('canceled while waiting'));
    await expect(pAborted).rejects.toThrow(/canceled while waiting/);

    // Release capacity -> p1 and p3 flush in FIFO order, skipping aborted p2.
    sock.releaseOneWriteSlot();
    sock.releaseOneWriteSlot();
    expect(await p1).toBe(true);
    expect(await p3).toBe(true);
    expect(order).toEqual([1, 3]);
    expect(sock.committedPayloads).toEqual([
      new Uint8Array([1]),
      new Uint8Array([3]),
    ]);
  });

  it('wakes pending reader with null and pending writers with false on close, and resolves whenClosed()', async () => {
    const sock = new MockLoopbackSocket(64, 64, 1);
    sock.consumeWriteSlot();

    let whenClosedResolved = false;
    const closedPromise = sock.whenClosed().then(() => {
      whenClosedResolved = true;
    });

    const pendingRead = sock.read();
    const pendingWrite1 = sock.write(new Uint8Array([1, 2]));
    const pendingWrite2 = sock.write(new Uint8Array([3, 4]));

    await new Promise((r) => setTimeout(r, 0));
    expect(whenClosedResolved).toBe(false);

    await sock.close();
    await closedPromise;
    expect(whenClosedResolved).toBe(true);
    expect(await pendingRead).toBeNull();
    expect(await pendingWrite1).toBe(false);
    expect(await pendingWrite2).toBe(false);
    expect(await sock.write(new Uint8Array([1, 2]))).toBe(false);
  });

  it('transitions through CLOSING before CLOSED and immediately resolves reads with null', async () => {
    const sock = new MockLoopbackSocket(64, 64, 1);
    sock.setManualCloseCompletion(true);

    const pendingRead = sock.read();
    const closePromise = sock.close();
    expect(sock.state).toBe(SocketState.CLOSING);
    expect(sock.isOpen).toBe(false);
    expect(sock.isClosing).toBe(true);
    expect(sock.isClosed).toBe(false);

    // Pending and new reads both resolve immediately with null while CLOSING,
    // even if the subclass still holds unread inbound datagrams.
    expect(await pendingRead).toBeNull();
    sock.enqueueInbound(new Uint8Array([7, 8]));
    expect(await sock.read()).toBeNull();

    // New writes fail while closing.
    expect(await sock.write(new Uint8Array([1, 2]))).toBe(false);

    sock.simulateClose();
    await closePromise;
    expect(sock.state).toBe(SocketState.CLOSED);
    expect(sock.isClosed).toBe(true);
  });
});
