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

import { ReliableSocket } from './socket';

export const DEFAULT_MAX_DATAGRAM_SIZE_BYTES = 1500;

export interface ForwardingSocketOptions {
  /**
   * Maximum unread datagrams buffered in each direction before `write()` waits
   * for backpressure, or `null` / `undefined` for an unbounded queue.
   * Must be a positive integer when set.
   */
  queueDepth?: number | null;
  maxMessageSizeBytes?: number;
  maxFirstToSecondSizeBytes?: number;
  maxSecondToFirstSizeBytes?: number;
}

class ForwardingSocket extends ReliableSocket {
  private sibling: ForwardingSocket | null = null;
  private readonly readQueue: Uint8Array[] = [];
  private readonly queueDepth: number | null;

  constructor(
    queueDepth: number | null,
    maxWriteMessageSizeBytes: number,
    maxReadMessageSizeBytes: number,
  ) {
    super(maxWriteMessageSizeBytes, maxReadMessageSizeBytes);
    this.queueDepth = queueDepth;
  }

  setSibling(sibling: ForwardingSocket): void {
    this.sibling = sibling;
  }

  protected override doRead(): Uint8Array | null {
    if (this.readQueue.length === 0) {
      return null;
    }
    const datagram = this.readQueue.shift()!;
    if (this.sibling === null) {
      if (this.readQueue.length === 0) {
        this.shutDown();
      }
    } else if (this.sibling.hasWriteCapacity()) {
      this.sibling.wakeOneWriter();
    }
    return datagram;
  }

  protected override doTryWrite(data: Uint8Array): boolean | null {
    if (!this.isOpen || this.sibling === null) {
      return false;
    }
    if (!this.hasWriteCapacity()) {
      return null;
    }
    this.sibling.readQueue.push(data.slice());
    this.sibling.wakeReader();
    return true;
  }

  protected override doClose(): void {
    this.disconnect();
  }

  private hasWriteCapacity(): boolean {
    return (
      this.sibling === null ||
      this.queueDepth === null ||
      this.sibling.readQueue.length < this.queueDepth
    );
  }

  private disconnect(): void {
    this.shutDown();
    if (this.sibling !== null) {
      const peer = this.sibling;
      this.sibling = null;
      peer.sibling = null;
      peer.onPeerClosed();
    }
  }

  private onPeerClosed(): void {
    if (!this.isOpen || this.readQueue.length === 0) {
      this.shutDown();
      return;
    }
    this.wakeAllWriters();
  }

  private shutDown(): void {
    this.readQueue.length = 0;
    this.markClosed();
  }
}

/**
 * Connected pair of in-memory `ReliableSocket` endpoints that forward
 * datagrams to each other.
 *
 * Mirrors `pw::transport::ForwardingSocketPair` in
 * `pw_transport/forwarding_socket.h`.
 */
export class ForwardingSocketPair {
  static readonly DEFAULT_MAX_DATAGRAM_SIZE_BYTES =
    DEFAULT_MAX_DATAGRAM_SIZE_BYTES;

  readonly first: ReliableSocket;
  readonly second: ReliableSocket;

  static create(options: ForwardingSocketOptions = {}): ForwardingSocketPair {
    return new ForwardingSocketPair(options);
  }

  constructor(options: ForwardingSocketOptions = {}) {
    const queueDepth = options.queueDepth ?? null;
    const defaultMax =
      options.maxMessageSizeBytes ?? DEFAULT_MAX_DATAGRAM_SIZE_BYTES;
    const maxFirstToSecondSizeBytes =
      options.maxFirstToSecondSizeBytes ?? defaultMax;
    const maxSecondToFirstSizeBytes =
      options.maxSecondToFirstSizeBytes ?? defaultMax;

    if (
      queueDepth !== null &&
      (!Number.isInteger(queueDepth) || queueDepth <= 0)
    ) {
      throw new RangeError(
        `queueDepth must be a positive integer or null, got ${queueDepth}`,
      );
    }

    const first = new ForwardingSocket(
      queueDepth,
      maxFirstToSecondSizeBytes,
      maxSecondToFirstSizeBytes,
    );
    const second = new ForwardingSocket(
      queueDepth,
      maxSecondToFirstSizeBytes,
      maxFirstToSecondSizeBytes,
    );
    first.setSibling(second);
    second.setSibling(first);

    this.first = first;
    this.second = second;
  }

  async close(): Promise<void> {
    await Promise.all([this.first.close(), this.second.close()]);
  }
}
