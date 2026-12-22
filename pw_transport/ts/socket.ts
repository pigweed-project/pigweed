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

/** Lifecycle state of a {@link Socket}. */
export enum SocketState {
  /** Accepting reads and writes. */
  OPEN = 'OPEN',
  /** Local close initiated; draining outbound writes and rejecting new I/O. */
  CLOSING = 'CLOSING',
  /** Fully closed; all pending reads, writes, and close waiters have settled. */
  CLOSED = 'CLOSED',
}

/**
 * Abstract base class for bidirectional datagram sockets in `pw_transport`.
 *
 * A `Socket` transfers discrete `Uint8Array` datagrams up to its configured
 * read and write size limits. Lifecycle transitions are monotonic:
 * `OPEN -> CLOSING -> CLOSED` (or `OPEN -> CLOSED` on abrupt disconnect).
 *
 * Semantics:
 * - **Single reader**: Only one `read()` may be pending at a time; concurrent
 *   `read()` calls reject with an `Error`. `read()` resolves to `null` once
 *   the socket is no longer open.
 * - **FIFO backpressure**: `write(data, signal?)` queues callers in FIFO order
 *   when the transport is temporarily full, supports cancellation via
 *   `AbortSignal`, and resolves to `false` if the socket closes before the
 *   datagram is accepted.
 * - **Graceful close**: `close()` transitions from `OPEN` to `CLOSING`,
 *   immediately resolves any pending `read()` with `null`, and waits for the
 *   subclass to finish draining and invoke {@link markClosed}.
 *
 * Subclasses implement {@link doRead}, {@link doTryWrite}, and
 * {@link doClose}, and call {@link wakeReader}, {@link wakeOneWriter} /
 * {@link wakeAllWriters}, and {@link markClosed} as transport state changes.
 */
export abstract class Socket {
  protected readonly configuredMaxWriteSize: number;
  protected readonly configuredMaxReadSize: number;
  private state_: SocketState = SocketState.OPEN;
  private pendingReader: ((data: Uint8Array | null) => void) | null = null;
  private readonly writeWaiters: Array<{
    data: Uint8Array;
    resolve: (ok: boolean) => void;
    cleanup: () => void;
  }> = [];
  private readonly closeWaiters: Array<() => void> = [];

  protected constructor(maxWrite: number, maxRead: number = maxWrite) {
    if (
      !Number.isInteger(maxWrite) ||
      maxWrite < 0 ||
      !Number.isInteger(maxRead) ||
      maxRead < 0
    ) {
      throw new RangeError('Socket maximum message sizes must be non-negative');
    }
    this.configuredMaxWriteSize = maxWrite;
    this.configuredMaxReadSize = maxRead;
  }

  get state(): SocketState {
    return this.state_;
  }
  get isOpen(): boolean {
    return this.state_ === SocketState.OPEN;
  }
  get isClosing(): boolean {
    return this.state_ === SocketState.CLOSING;
  }
  get isClosed(): boolean {
    return this.state_ === SocketState.CLOSED;
  }
  get maxWriteMessageSizeBytes(): number {
    return this.isClosed ? 0 : this.configuredMaxWriteSize;
  }
  get maxReadMessageSizeBytes(): number {
    return this.isClosed ? 0 : this.configuredMaxReadSize;
  }

  /**
   * Reads the next datagram from the socket, or returns `null` on EOF/close.
   *
   * Rejects if another `read()` is already pending on this socket.
   */
  async read(): Promise<Uint8Array | null> {
    if (this.pendingReader !== null) {
      throw new Error('Another read() is already pending on this socket');
    }
    if (!this.isOpen) return null;
    const immediate = this.doRead();
    if (immediate !== null || !this.isOpen) return immediate;
    return new Promise((resolve) => {
      this.pendingReader = resolve;
    });
  }

  /**
   * Writes a single datagram, waiting in FIFO order if the transport is full.
   *
   * Resolves to `true` when accepted by the transport, or `false` if the
   * socket is closing or closed. Rejects with `RangeError` if `data` exceeds
   * `maxWriteMessageSizeBytes`, or with `signal.reason` if aborted while
   * waiting.
   */
  async write(data: Uint8Array, signal?: AbortSignal): Promise<boolean> {
    this.validateWriteSize(data.byteLength);
    if (signal?.aborted) {
      throw signal.reason ?? new Error('Write aborted');
    }
    if (!this.isOpen) return false;
    if (this.writeWaiters.length === 0) {
      const immediate = this.doTryWrite(data);
      if (immediate !== null) return immediate;
    }
    return new Promise((resolve, reject) => {
      const onAbort = () => {
        const idx = this.writeWaiters.indexOf(waiter);
        if (idx !== -1) this.writeWaiters.splice(idx, 1);
        cleanup();
        reject(signal?.reason ?? new Error('Write aborted'));
        this.wakeOneWriter();
      };
      const cleanup = () => {
        signal?.removeEventListener('abort', onAbort);
      };
      const waiter = { data, resolve, cleanup };
      signal?.addEventListener('abort', onAbort, { once: true });
      this.writeWaiters.push(waiter);
      this.wakeOneWriter();
    });
  }

  /**
   * Initiates a graceful close and resolves once the socket reaches `CLOSED`.
   *
   * Idempotent: calling `close()` multiple times returns a promise that
   * resolves when shutdown completes.
   */
  close(): Promise<void> {
    if (this.state_ === SocketState.OPEN) {
      this.state_ = SocketState.CLOSING;
      const reader = this.pendingReader;
      this.pendingReader = null;
      reader?.(null);
      this.doClose();
    }
    return this.whenClosed();
  }

  /** Resolves once the socket transitions to `CLOSED`. */
  whenClosed(): Promise<void> {
    if (this.state_ === SocketState.CLOSED) return Promise.resolve();
    return new Promise((resolve) => void this.closeWaiters.push(resolve));
  }

  /** Transitions to `CLOSED` and settles all pending read, write, and close waiters. */
  protected markClosed(): void {
    if (this.state_ === SocketState.CLOSED) return;
    this.state_ = SocketState.CLOSED;
    const reader = this.pendingReader;
    this.pendingReader = null;
    reader?.(null);
    while (this.writeWaiters.length > 0) {
      const waiter = this.writeWaiters.shift()!;
      waiter.cleanup();
      waiter.resolve(false);
    }
    while (this.closeWaiters.length > 0) this.closeWaiters.shift()!();
  }

  /** Attempts to deliver a datagram (or EOF) to a pending `read()` caller. */
  protected wakeReader(): void {
    if (this.pendingReader === null) return;
    const resolve = this.pendingReader;
    this.pendingReader = null;
    if (!this.isOpen) {
      resolve(null);
      return;
    }
    const data = this.doRead();
    if (data !== null || !this.isOpen) resolve(data);
    else this.pendingReader = resolve;
  }

  /** Attempts to hand the oldest queued `write()` to {@link doTryWrite}. */
  protected wakeOneWriter(): boolean {
    if (!this.isOpen || this.writeWaiters.length === 0) return false;
    const waiter = this.writeWaiters.shift()!;
    const result = this.doTryWrite(waiter.data);
    if (result === null) {
      if (this.isOpen) {
        this.writeWaiters.unshift(waiter);
      } else {
        waiter.cleanup();
        waiter.resolve(false);
      }
      return false;
    }
    waiter.cleanup();
    waiter.resolve(result);
    return true;
  }

  /** Drains as many queued `write()` callers as {@link doTryWrite} accepts. */
  protected wakeAllWriters(): void {
    while (this.wakeOneWriter()) {
      // Drain all ready writers.
    }
  }

  private validateWriteSize(sizeBytes: number): void {
    if (
      !Number.isInteger(sizeBytes) ||
      sizeBytes < 0 ||
      sizeBytes > this.configuredMaxWriteSize
    ) {
      throw new RangeError(`Invalid write size ${sizeBytes}`);
    }
  }

  /** Non-blocking read hook: returns the next datagram, or `null` if none is ready. */
  protected abstract doRead(): Uint8Array | null;
  /**
   * Non-blocking write hook: returns `true` if accepted, `false` if permanently
   * closed, or `null` if the transport is full and the caller should wait.
   */
  protected abstract doTryWrite(data: Uint8Array): boolean | null;
  /** Initiates subclass-specific shutdown and eventually calls {@link markClosed}. */
  protected abstract doClose(): void;
}

/**
 * Nominal base class for sockets that guarantee reliable, in-order datagram
 * delivery (no silent drops or reordering).
 */
export abstract class ReliableSocket extends Socket {
  // Brand to prevent unreliable Socket subclasses from being structurally
  // assignable to ReliableSocket.
  declare protected readonly _reliableBrand: true;
}

/** Accepts incoming {@link Socket} connections. */
export interface Listener {
  accept(): Promise<Socket>;
  close(): Promise<void>;
}

/** Accepts incoming {@link ReliableSocket} connections. */
export interface ReliableListener extends Listener {
  accept(): Promise<ReliableSocket>;
  close(): Promise<void>;
}

/** Establishes outbound {@link Socket} connections. */
export interface Connector {
  connect(): Promise<Socket>;
}

/** Establishes outbound {@link ReliableSocket} connections. */
export interface ReliableConnector extends Connector {
  connect(): Promise<ReliableSocket>;
}
