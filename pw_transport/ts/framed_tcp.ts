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

import * as net from 'net';

import {
  type ReliableConnector,
  type ReliableListener,
  ReliableSocket,
} from './socket';

export const DEFAULT_FRAMED_TCP_MAX_MESSAGE_SIZE_BYTES = 64 * 1024;
export const DEFAULT_FRAMED_TCP_QUEUE_DEPTH = 4;

const HDR = 4;
const MAX_U32 = 0xffffffff;

/** Configuration options for framed TCP sockets, listeners, and connectors. */
export interface FramedTcpOptions {
  maxMessageSizeBytes?: number;
  readQueueDepth?: number;
  writeQueueDepth?: number;
  onError?: (error: Error) => void;
}

interface NormOpts {
  maxMessageSizeBytes: number;
  readQueueDepth: number;
  writeQueueDepth: number;
  onError?: (error: Error) => void;
}

function checkInt(v: number, min: number, max = MAX_U32): number {
  if (!Number.isInteger(v) || v < min || v > max) {
    throw new RangeError(`Value ${v} out of range [${min}, ${max}]`);
  }
  return v;
}

function normalizeOptions(opts: FramedTcpOptions = {}): NormOpts {
  const {
    maxMessageSizeBytes = DEFAULT_FRAMED_TCP_MAX_MESSAGE_SIZE_BYTES,
    readQueueDepth = DEFAULT_FRAMED_TCP_QUEUE_DEPTH,
    writeQueueDepth = DEFAULT_FRAMED_TCP_QUEUE_DEPTH,
    onError,
  } = opts;
  return {
    maxMessageSizeBytes: checkInt(maxMessageSizeBytes, 0),
    readQueueDepth: checkInt(readQueueDepth, 1),
    writeQueueDepth: checkInt(writeQueueDepth, 1),
    onError,
  };
}

const readU32 = (b: Uint8Array, off = 0) =>
  new DataView(b.buffer, b.byteOffset + off, HDR).getUint32(0, true);

/**
 * Node.js {@link ReliableSocket} backed by a TCP socket using 4-byte
 * little-endian length-prefixed datagram framing (interoperable with C++
 * `pw_transport/cpp:framed_tcp`).
 */
export class FramedTcpSocket extends ReliableSocket {
  private readonly rxMax: number;
  private readonly txMax: number;
  private readonly onError?: (error: Error) => void;
  private readonly rxQ: Uint8Array[] = [];
  private readonly txQ: Uint8Array[] = [];
  private rxBuf: Uint8Array = new Uint8Array(0);
  private rxPaused = false;
  private txPending = 0;
  private writing = false;
  private disconnected = false;
  private hadUnreadOnClose = false;
  private lastErr: Error | null = null;

  constructor(
    private readonly sock: net.Socket,
    opts: FramedTcpOptions = {},
  ) {
    const norm = normalizeOptions(opts);
    super(norm.maxMessageSizeBytes, norm.maxMessageSizeBytes);
    this.rxMax = norm.readQueueDepth;
    this.txMax = norm.writeQueueDepth;
    this.onError = norm.onError;
    this.sock.setNoDelay(true);
    this.sock.on('data', (chunk: Buffer) => this.handleData(chunk));
    this.sock.on('end', () => this.handlePeerEof());
    this.sock.on('close', () => this.handlePeerEof());
    this.sock.on('error', (err: Error) => {
      if (this.disconnected) return;
      this.lastErr = err;
      this.rxBuf = new Uint8Array(0);
      this.endConnection(true);
      this.onError?.(err);
    });
  }

  get lastError(): Error | null {
    return this.lastErr;
  }

  private get canRead(): boolean {
    return !this.disconnected && this.isOpen;
  }

  protected override doRead(): Uint8Array | null {
    if (this.rxQ.length === 0) return null;
    const datagram = this.rxQ.shift()!;
    if (this.rxBuf.byteLength > 0 && this.isOpen) this.processRxBuffer();
    if (this.rxPaused && this.canRead && this.rxQ.length < this.rxMax) {
      this.rxPaused = false;
      this.sock.resume();
    }
    if (this.disconnected && !this.rxQ.length && !this.rxBuf.byteLength) {
      this.markClosed();
    }
    return datagram;
  }

  protected override doTryWrite(payload: Uint8Array): boolean | null {
    if (!this.canRead) return false;
    if (this.txPending >= this.txMax) return null;
    this.txPending += 1;
    const frame = new Uint8Array(HDR + payload.byteLength);
    new DataView(frame.buffer, 0, HDR).setUint32(0, payload.byteLength, true);
    frame.set(payload, HDR);
    this.txQ.push(frame);
    this.pumpWrites();
    return true;
  }

  protected override doClose(): void {
    this.hadUnreadOnClose = this.rxQ.length > 0 || this.rxBuf.byteLength > 0;
    this.rxQ.length = 0;
    this.rxBuf = new Uint8Array(0);
    if (this.rxPaused) {
      this.rxPaused = false;
      this.sock.resume();
    }
    if (this.disconnected || (!this.txQ.length && !this.writing)) {
      this.shutDown(this.hadUnreadOnClose);
    }
  }

  private handleData(chunk: Uint8Array): void {
    if (!this.canRead) return;
    const bytes = new Uint8Array(
      chunk.buffer,
      chunk.byteOffset,
      chunk.byteLength,
    );
    if (this.rxBuf.byteLength === 0) {
      this.rxBuf = bytes;
    } else {
      const merged = new Uint8Array(this.rxBuf.byteLength + bytes.byteLength);
      merged.set(this.rxBuf, 0);
      merged.set(bytes, this.rxBuf.byteLength);
      this.rxBuf = merged;
    }
    this.processRxBuffer();
  }

  private processRxBuffer(): void {
    while (this.isOpen && this.rxQ.length < this.rxMax) {
      if (this.rxBuf.byteLength < HDR) break;
      const size = readU32(this.rxBuf);
      if (size > this.configuredMaxReadSize) {
        const err = new RangeError(
          `Incoming frame size (${size}) exceeds maxReadMessageSizeBytes (${this.configuredMaxReadSize})`,
        );
        this.lastErr = err;
        this.rxBuf = new Uint8Array(0);
        this.endConnection(true);
        this.onError?.(err);
        return;
      }
      const total = HDR + size;
      if (this.rxBuf.byteLength < total) break;
      this.rxQ.push(this.rxBuf.slice(HDR, total));
      this.rxBuf = this.rxBuf.subarray(total);
      this.wakeReader();
    }
    if (this.canRead && this.rxQ.length >= this.rxMax && !this.rxPaused) {
      this.rxPaused = true;
      this.sock.pause();
    }
  }

  private handlePeerEof(): void {
    if (this.disconnected) return;
    if (!this.isOpen) {
      this.shutDown(this.hadUnreadOnClose);
      return;
    }
    let off = 0;
    let eofErr: Error | null = null;
    while (off < this.rxBuf.byteLength) {
      const rem = this.rxBuf.byteLength - off;
      const size = rem >= HDR ? readU32(this.rxBuf, off) : -1;
      if (size < 0 || size > this.configuredMaxReadSize || rem < HDR + size) {
        const trailing = this.rxBuf.byteLength - off;
        this.rxBuf = this.rxBuf.subarray(0, off);
        eofErr =
          size > this.configuredMaxReadSize
            ? new RangeError(
                `Incoming frame size (${size}) exceeds maxReadMessageSizeBytes (${this.configuredMaxReadSize})`,
              )
            : new Error(
                `Peer disconnected mid-frame with ${trailing} trailing byte(s)`,
              );
        this.lastErr = eofErr;
        break;
      }
      off += HDR + size;
    }
    this.processRxBuffer();
    this.endConnection(false);
    if (eofErr !== null) this.onError?.(eofErr);
  }

  private pumpWrites(): void {
    if (this.writing || this.disconnected) return;
    const frame = this.txQ.shift();
    if (frame === undefined) {
      if (this.isClosing) this.shutDown(this.hadUnreadOnClose);
      return;
    }
    this.writing = true;
    this.sock.write(frame, (err) => {
      if (this.disconnected) return;
      this.writing = false;
      this.releaseWriteSlot();
      if (err) {
        this.lastErr = err;
        this.rxBuf = new Uint8Array(0);
        this.endConnection(true);
        this.onError?.(err);
        return;
      }
      this.wakeOneWriter();
      if (this.isClosing && !this.txQ.length) {
        this.shutDown(this.hadUnreadOnClose);
      } else {
        this.pumpWrites();
      }
    });
  }

  private releaseWriteSlot(): void {
    if (this.txPending > 0) this.txPending -= 1;
  }

  private endConnection(destroy: boolean): void {
    if (!this.isOpen || (!this.rxQ.length && !this.rxBuf.byteLength)) {
      this.shutDown(destroy);
    } else {
      this.disconnect(destroy);
      this.wakeAllWriters();
    }
  }

  private shutDown(destroy: boolean): void {
    this.disconnect(destroy);
    this.rxQ.length = 0;
    this.rxBuf = new Uint8Array(0);
    if (this.sock.closed || this.sock.destroyed) {
      this.markClosed();
    } else {
      this.sock.once('close', () => this.markClosed());
    }
  }

  private disconnect(destroy: boolean): void {
    if (this.disconnected) return;
    this.disconnected = true;
    const dropped = this.txQ.length + (this.writing ? 1 : 0);
    this.txPending = Math.max(0, this.txPending - dropped);
    this.txQ.length = 0;
    this.writing = false;
    if (this.rxPaused) {
      this.rxPaused = false;
      this.sock.resume();
    }
    if (destroy || dropped > 0) this.sock.destroy();
    else this.sock.end(() => this.sock.destroy());
  }
}

/**
 * TCP listener that accepts incoming {@link FramedTcpSocket} connections.
 * Construct via {@link FramedTcpListener.listen}.
 */
export class FramedTcpListener implements ReliableListener {
  private readonly options: NormOpts;
  private server: net.Server | null;
  private boundPort: number;
  private closed = false;
  private closePromise: Promise<void> | null = null;
  private lastErr: Error | null = null;
  private readonly acceptedQ: FramedTcpSocket[] = [];
  private readonly waiters: Array<{
    resolve: (s: FramedTcpSocket) => void;
    reject: (e: Error) => void;
  }> = [];

  static listen(
    port = 0,
    options: FramedTcpOptions = {},
    host = '127.0.0.1',
  ): Promise<FramedTcpListener> {
    checkInt(port, 0, 65535);
    const normOpts = normalizeOptions(options);
    return new Promise<FramedTcpListener>((resolve, reject) => {
      const srv = net.createServer();
      const onErr = (err: Error) => {
        srv.close();
        reject(err);
      };
      srv.once('error', onErr);
      srv.listen(port, host, () => {
        srv.off('error', onErr);
        const addr = srv.address();
        const boundPort =
          typeof addr === 'object' && addr !== null ? addr.port : 0;
        resolve(new FramedTcpListener(srv, boundPort, normOpts));
      });
    });
  }

  private constructor(
    server: net.Server,
    boundPort: number,
    options: NormOpts,
  ) {
    this.server = server;
    this.boundPort = boundPort;
    this.options = options;
    server.on('connection', (s) => this.handleConnection(s));
    server.on('error', (err: Error) => {
      if (this.closed) return;
      this.lastErr = err;
      void this.close(err);
      this.options.onError?.(err);
    });
  }

  get port(): number {
    return this.boundPort;
  }

  get lastError(): Error | null {
    return this.lastErr;
  }

  accept(): Promise<FramedTcpSocket> {
    if (this.closed) {
      return Promise.reject(this.lastErr ?? new Error('Listener is closed'));
    }
    if (this.acceptedQ.length > 0) {
      return Promise.resolve(this.acceptedQ.shift()!);
    }
    return new Promise((resolve, reject) => {
      this.waiters.push({ resolve, reject });
    });
  }

  close(cause?: Error): Promise<void> {
    if (this.closePromise !== null) return this.closePromise;
    this.closed = true;
    if (cause && !this.lastErr) {
      this.lastErr = cause;
    }
    this.boundPort = 0;
    const queued = this.acceptedQ.splice(0);
    if (this.server !== null) {
      this.server.close();
      this.server.unref();
      this.server = null;
    }
    const rejectErr = this.lastErr ?? new Error('FramedTcpListener closed');
    while (this.waiters.length > 0) {
      this.waiters.shift()!.reject(rejectErr);
    }
    this.closePromise = Promise.all(queued.map((s) => s.close())).then(
      () => undefined,
    );
    return this.closePromise;
  }

  private handleConnection(tcpSocket: net.Socket): void {
    if (this.closed) {
      tcpSocket.destroy();
      return;
    }
    const socket = new FramedTcpSocket(tcpSocket, this.options);
    const waiter = this.waiters.shift();
    if (waiter) waiter.resolve(socket);
    else this.acceptedQ.push(socket);
  }
}

/** Connects over TCP to a peer speaking 4-byte length-prefixed frames. */
export class FramedTcpConnector implements ReliableConnector {
  private readonly host: string;
  private readonly port: number;
  private readonly options: NormOpts;
  private closed = false;
  private readonly pending = new Set<net.Socket>();

  constructor(port: number, options?: FramedTcpOptions);
  constructor(host: string, port: number, options?: FramedTcpOptions);
  constructor(
    hostOrPort: string | number,
    portOrOptions?: number | FramedTcpOptions,
    options?: FramedTcpOptions,
  ) {
    if (typeof hostOrPort === 'number') {
      this.host = '127.0.0.1';
      this.port = checkInt(hostOrPort, 1, 65535);
      this.options = normalizeOptions(
        (portOrOptions as FramedTcpOptions) ?? {},
      );
    } else {
      if (typeof portOrOptions !== 'number') {
        throw new TypeError('Numeric port required when host is specified');
      }
      this.host = hostOrPort;
      this.port = checkInt(portOrOptions, 1, 65535);
      this.options = normalizeOptions(options ?? {});
    }
  }

  connect(): Promise<FramedTcpSocket> {
    if (this.closed) return Promise.reject(new Error('Connector is closed'));
    return new Promise((resolve, reject) => {
      const sock = net.createConnection({ host: this.host, port: this.port });
      this.pending.add(sock);
      const onConnect = () => {
        sock.off('error', onError);
        this.pending.delete(sock);
        if (this.closed) {
          sock.destroy();
          reject(new Error('FramedTcpConnector is closed'));
        } else {
          resolve(new FramedTcpSocket(sock, this.options));
        }
      };
      const onError = (err: Error) => {
        sock.off('connect', onConnect);
        this.pending.delete(sock);
        sock.destroy();
        reject(err);
      };
      sock.once('connect', onConnect);
      sock.once('error', onError);
    });
  }

  async close(): Promise<void> {
    this.closed = true;
    for (const sock of this.pending) sock.destroy(new Error('Closed'));
    this.pending.clear();
  }
}
