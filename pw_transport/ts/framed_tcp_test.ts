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

import * as childProcess from 'child_process';
import * as fs from 'fs';
import * as net from 'net';
import * as path from 'path';

import { ReliableSocket } from 'pigweedjs/pw_transport';
import {
  FramedTcpConnector,
  FramedTcpListener,
  type FramedTcpOptions,
  type FramedTcpSocket,
} from 'pigweedjs/pw_transport/framed_tcp';

const encoder = new TextEncoder();
const decoder = new TextDecoder();

async function waitUntil(
  predicate: () => boolean,
  timeoutMs = 2000,
): Promise<void> {
  const deadline = Date.now() + timeoutMs;
  while (!predicate()) {
    if (Date.now() >= deadline) {
      throw new Error(`Timed out after ${timeoutMs}ms waiting for condition`);
    }
    await new Promise((r) => setTimeout(r, 5));
  }
}

function resolveRunfile(relPath: string): string | null {
  const candidates = [
    path.resolve(process.cwd(), relPath),
    path.join(process.env.RUNFILES_DIR ?? '', '_main', relPath),
    path.join(process.env.RUNFILES_DIR ?? '', 'pigweed', relPath),
    path.join(process.env.TEST_SRCDIR ?? '', '_main', relPath),
    path.join(process.env.TEST_SRCDIR ?? '', 'pigweed', relPath),
  ];
  for (const candidate of candidates) {
    if (fs.existsSync(candidate)) {
      return candidate;
    }
  }
  if (!process.env.BAZEL_TEST && !process.env.TEST_SRCDIR) {
    return null;
  }
  throw new Error(
    `Could not locate runfile ${relPath} in candidates: ${candidates.join(', ')}`,
  );
}

async function createConnectedPair(options: FramedTcpOptions = {}): Promise<{
  listener: FramedTcpListener;
  client: ReliableSocket;
  server: ReliableSocket;
}> {
  const listener = await FramedTcpListener.listen(0, options);
  const connector = new FramedTcpConnector('127.0.0.1', listener.port, options);
  const [client, server] = await Promise.all([
    connector.connect(),
    listener.accept(),
  ]);
  return { listener, client, server };
}

describe('FramedTcp (TypeScript <-> TypeScript)', () => {
  it('exchanges datagrams bidirectionally including zero-length datagrams', async () => {
    const { listener, client, server } = await createConnectedPair();
    try {
      expect(listener.port).toBeGreaterThan(0);

      expect(await client.write(encoder.encode('hello tcp'))).toBe(true);
      expect(await client.write(new Uint8Array(0))).toBe(true);
      expect(await client.write(encoder.encode('after empty'))).toBe(true);

      const rx1 = await server.read();
      expect(decoder.decode(rx1!)).toBe('hello tcp');

      const rxEmpty = await server.read();
      expect(rxEmpty).not.toBeNull();
      expect(rxEmpty!.byteLength).toBe(0);

      const rx2 = await server.read();
      expect(decoder.decode(rx2!)).toBe('after empty');

      expect(await server.write(encoder.encode('server reply'))).toBe(true);
      const reply = await client.read();
      expect(decoder.decode(reply!)).toBe('server reply');
    } finally {
      await client.close();
      await server.close();
      await listener.close();
    }
  });

  it('transfers 64 KiB payloads accurately across TCP segments', async () => {
    const payloadSize = 64 * 1024;
    const { listener, client, server } = await createConnectedPair({
      maxMessageSizeBytes: payloadSize,
    });
    try {
      const payload = new Uint8Array(payloadSize);
      for (let i = 0; i < payloadSize; i++) {
        payload[i] = i % 251;
      }

      const [, received] = await Promise.all([
        client.write(payload),
        server.read(),
      ]);
      expect(received).not.toBeNull();
      expect(received!.byteLength).toBe(payloadSize);
      expect(received).toEqual(payload);
    } finally {
      await client.close();
      await server.close();
      await listener.close();
    }
  });

  it('reassembles partial headers, split payloads, and coalesced frames', async () => {
    const listener = await FramedTcpListener.listen(0);
    const acceptPromise = listener.accept();
    const rawPeer = net.createConnection({
      host: '127.0.0.1',
      port: listener.port,
    });
    await new Promise<void>((resolve, reject) => {
      rawPeer.once('connect', () => resolve());
      rawPeer.once('error', reject);
    });
    const server = await acceptPromise;

    try {
      // Send a 5-byte frame ("hello") split across 3 tiny chunks: 2 header bytes, 2 header + 2 payload bytes, 3 payload bytes.
      rawPeer.write(new Uint8Array([5, 0]));
      await new Promise((r) => setTimeout(r, 10));
      rawPeer.write(new Uint8Array([0, 0, 0x68, 0x65]));
      await new Promise((r) => setTimeout(r, 10));
      rawPeer.write(new Uint8Array([0x6c, 0x6c, 0x6f]));

      const first = await server.read();
      expect(decoder.decode(first!)).toBe('hello');

      // Send two coalesced frames ("one" and "two") + an empty frame in a single write.
      const coalesced = new Uint8Array([
        3, 0, 0, 0, 0x6f, 0x6e, 0x65, 0, 0, 0, 0, 3, 0, 0, 0, 0x74, 0x77, 0x6f,
      ]);
      rawPeer.write(coalesced);

      const m1 = await server.read();
      expect(decoder.decode(m1!)).toBe('one');
      const mEmpty = await server.read();
      expect(mEmpty).not.toBeNull();
      expect(mEmpty!.byteLength).toBe(0);
      const m2 = await server.read();
      expect(decoder.decode(m2!)).toBe('two');
    } finally {
      rawPeer.destroy();
      await server.close();
      await listener.close();
    }
  });

  it('closes connection immediately when receiving an oversized frame header', async () => {
    const errors: Error[] = [];
    const listener = await FramedTcpListener.listen(0, {
      maxMessageSizeBytes: 4,
      onError: (err) => errors.push(err),
    });
    const connector = new FramedTcpConnector('127.0.0.1', listener.port, {
      maxMessageSizeBytes: 64,
    });
    const [client, server] = await Promise.all([
      connector.connect(),
      listener.accept(),
    ]);

    try {
      expect(await client.write(encoder.encode('too long'))).toBe(true);
      expect(await server.read()).toBeNull();
      await server.whenClosed();
      expect(server.isClosed).toBe(true);
      expect(server.lastError).toBeInstanceOf(RangeError);
      expect(server.lastError?.message).toMatch(/exceeds/);
      expect(errors).toHaveLength(1);
      expect(errors[0]).toBe(server.lastError);
    } finally {
      await client.close();
      await server.close();
      await listener.close();
    }
  });

  it('closes connection on mid-frame EOF (incomplete header or incomplete payload)', async () => {
    const errors: Error[] = [];
    const listener = await FramedTcpListener.listen(0, {
      onError: (err) => errors.push(err),
    });
    let peer1: net.Socket | undefined;
    let server1: FramedTcpSocket | undefined;
    let peer2: net.Socket | undefined;
    let server2: FramedTcpSocket | undefined;
    try {
      // Case 1: Incomplete 2-byte header before EOF.
      const accept1 = listener.accept();
      peer1 = net.createConnection({
        host: '127.0.0.1',
        port: listener.port,
      });
      await new Promise<void>((resolve) => peer1!.once('connect', resolve));
      server1 = await accept1;
      peer1.end(new Uint8Array([10, 0]));
      expect(await server1.read()).toBeNull();
      expect(server1.isClosed).toBe(true);
      expect(server1.lastError).toBeInstanceOf(Error);
      expect(server1.lastError?.message).toMatch(/mid-frame/);

      // Case 2: 10-byte header followed by only 3 bytes before EOF.
      const accept2 = listener.accept();
      peer2 = net.createConnection({
        host: '127.0.0.1',
        port: listener.port,
      });
      await new Promise<void>((resolve) => peer2!.once('connect', resolve));
      server2 = await accept2;
      peer2.end(new Uint8Array([10, 0, 0, 0, 0x61, 0x62, 0x63]));
      expect(await server2.read()).toBeNull();
      expect(server2.isClosed).toBe(true);
      expect(server2.lastError).toBeInstanceOf(Error);
      expect(server2.lastError?.message).toMatch(/mid-frame/);
      expect(errors).toHaveLength(2);
    } finally {
      peer1?.destroy();
      peer2?.destroy();
      await server1?.close();
      await server2?.close();
      await listener.close();
    }
  });

  it('validates port synchronously and propagates socket/listener errors to lastError and onError', async () => {
    // 1. Synchronous port validation in FramedTcpConnector and FramedTcpListener.listen
    expect(() => new FramedTcpConnector('127.0.0.1', 0)).toThrow(RangeError);
    expect(() => new FramedTcpConnector('127.0.0.1', -1)).toThrow(RangeError);
    expect(() => new FramedTcpConnector('127.0.0.1', 70000)).toThrow(
      RangeError,
    );
    expect(() => new FramedTcpConnector(0)).toThrow(RangeError);
    expect(() => FramedTcpListener.listen(-1)).toThrow(RangeError);
    expect(() => FramedTcpListener.listen(70000)).toThrow(RangeError);

    // 2. Underlying socket and listener error events
    const listenerErrors: Error[] = [];
    const listener = await FramedTcpListener.listen(0, {
      onError: (err) => listenerErrors.push(err),
    });
    const connector = new FramedTcpConnector('127.0.0.1', listener.port);
    const [client, server] = await Promise.all([
      connector.connect(),
      listener.accept(),
    ]);

    try {
      const sockErr = new Error('simulated tcp reset');
      (server as any).sock.emit('error', sockErr);
      expect(await server.read()).toBeNull();
      expect(server.lastError).toBe(sockErr);
      expect(listenerErrors).toContain(sockErr);

      const pendingAccept = listener.accept();
      const srvErr = new Error('simulated listener failure');
      (listener as any).server.emit('error', srvErr);
      await expect(pendingAccept).rejects.toBe(srvErr);
      expect(listener.lastError).toBe(srvErr);
      expect(listenerErrors).toContain(srvErr);
    } finally {
      await client.close();
      await server.close();
      await listener.close();
    }
  });

  it('enforces writeQueueDepth and readQueueDepth backpressure and drains on close/disconnect', async () => {
    const { listener, client, server } = await createConnectedPair({
      readQueueDepth: 2,
      writeQueueDepth: 2,
    });

    try {
      // Send 3 messages and close client: client flushes all 3 before closing,
      // and server drains all 3 even with readQueueDepth = 2 and writeQueueDepth = 2.
      const writes = Promise.all([
        client.write(encoder.encode('msg-1')),
        client.write(encoder.encode('msg-2')),
        client.write(encoder.encode('msg-3')),
      ]);
      expect(await writes).toEqual([true, true, true]);
      await client.close();

      expect(decoder.decode((await server.read())!)).toBe('msg-1');
      expect(decoder.decode((await server.read())!)).toBe('msg-2');
      expect(decoder.decode((await server.read())!)).toBe('msg-3');
      expect(await server.read()).toBeNull();
      await server.whenClosed();
      expect(server.isClosed).toBe(true);
    } finally {
      await client.close();
      await server.close();
      await listener.close();
    }
  });

  it('discards unread inbound datagrams on local close() and rejects pending accept() when listener closes', async () => {
    const listener = await FramedTcpListener.listen(0);
    const connector = new FramedTcpConnector(listener.port);
    const [client, server] = await Promise.all([
      connector.connect(),
      listener.accept(),
    ]);

    try {
      // Closing listener rejects pending accept() calls while keeping established sockets open.
      const pendingAccept = listener.accept();
      await listener.close();
      await expect(pendingAccept).rejects.toThrow(/closed/i);

      expect(await client.write(encoder.encode('still open'))).toBe(true);
      expect(decoder.decode((await server.read())!)).toBe('still open');

      // Send another frame and wait until server buffers it, then close server locally.
      expect(await client.write(encoder.encode('unread frame'))).toBe(true);
      await waitUntil(() => (server as any).rxQ.length > 0);

      await server.close();
      expect(await server.read()).toBeNull();
    } finally {
      await client.close();
      await server.close();
      await listener.close();
    }
  });

  it('resumes paused socket and completes close() when unread rx and in-flight writes overlap', async () => {
    const { listener, client, server } = await createConnectedPair({
      readQueueDepth: 1,
      writeQueueDepth: 4,
    });
    try {
      // Fill server's readQueue so server pauses its underlying net.Socket.
      expect(await client.write(encoder.encode('fill-1'))).toBe(true);
      expect(await client.write(encoder.encode('fill-2'))).toBe(true);
      await waitUntil(() => (server as any).rxPaused === true);
      expect((server as any).rxPaused).toBe(true);

      // Start an in-flight outbound write on server and immediately close while rxPaused.
      // Because write() executes doTryWrite() synchronously before its first await,
      // the frame is already queued in txQ when server.close() runs.
      const writePromise = server.write(encoder.encode('outbound'));
      await server.close();
      expect(await writePromise).toBe(true);
      expect(server.isClosed).toBe(true);
      expect((server as any).rxPaused).toBe(false);
      expect((server as any).hadUnreadOnClose).toBe(true);
    } finally {
      await client.close();
      await server.close();
      await listener.close();
    }
  });

  it('destroys socket on peer EOF when outbound writes are still pending', async () => {
    const { listener, client, server } = await createConnectedPair({
      maxMessageSizeBytes: 64 * 1024,
      writeQueueDepth: 4,
    });
    try {
      const rawSock = (client as any).sock as net.Socket;
      const origDestroy = rawSock.destroy.bind(rawSock);
      const origEnd = rawSock.end.bind(rawSock);
      let destroyCalled = false;
      let endCalled = false;
      rawSock.destroy = ((...args: Parameters<net.Socket['destroy']>) => {
        destroyCalled = true;
        return origDestroy(...args);
      }) as typeof rawSock.destroy;
      rawSock.end = ((...args: Parameters<net.Socket['end']>) => {
        endCalled = true;
        return origEnd(...args);
      }) as typeof rawSock.end;
      // Stall sock.write() so `this.writing` remains true when peer EOF arrives.
      rawSock.write = (() => false) as typeof rawSock.write;

      const payload = new Uint8Array(64 * 1024);
      const w1 = client.write(payload);
      const w2 = client.write(payload);
      expect((client as any).writing).toBe(true);
      await server.close();
      await Promise.all([w1, w2]);
      await client.whenClosed();
      expect(client.isClosed).toBe(true);
      expect(destroyCalled).toBe(true);
      expect(endCalled).toBe(false);
    } finally {
      await client.close();
      await server.close();
      await listener.close();
    }
  });

  it('shuts down cleanly when peer EOF arrives during CLOSING while txQ drains', async () => {
    const errors: Error[] = [];
    const { listener, client, server } = await createConnectedPair({
      writeQueueDepth: 4,
      onError: (err) => errors.push(err),
    });
    try {
      // Queue two frames so txQ is non-empty when close() enters CLOSING.
      const w1 = server.write(encoder.encode('first'));
      const w2 = server.write(encoder.encode('second'));
      const closePromise = server.close();
      expect(server.isClosing).toBe(true);

      // Simulate peer FIN ('end') arriving while txQ is still draining.
      (server as any).sock.emit('end');
      await Promise.all([w1, w2]);
      await closePromise;
      expect(server.isClosed).toBe(true);
      expect(errors).toHaveLength(0);
    } finally {
      await client.close();
      await server.close();
      await listener.close();
    }
  });

  it('does not invoke onError twice when sock.write fails and then emits error', async () => {
    const errors: Error[] = [];
    const { listener, client, server } = await createConnectedPair({
      onError: (err) => errors.push(err),
    });
    try {
      const writeErr = new Error('simulated write failure');
      const rawSock = (server as any).sock as net.Socket;
      rawSock.write = ((_chunk: unknown, cb?: (err?: Error | null) => void) => {
        cb?.(writeErr);
        process.nextTick(() => rawSock.emit('error', writeErr));
        return false;
      }) as typeof rawSock.write;

      await server.write(encoder.encode('boom'));
      await server.whenClosed();
      await new Promise((r) => setTimeout(r, 0));
      expect(errors).toEqual([writeErr]);
    } finally {
      await client.close();
      await server.close();
      await listener.close();
    }
  });

  it('fails queued writers and clears partial rxBuf when sock.write reports an error', async () => {
    const errors: Error[] = [];
    const { listener, client, server } = await createConnectedPair({
      writeQueueDepth: 1,
      onError: (err) => errors.push(err),
    });
    try {
      // Seed a partial inbound header in rxBuf (2 of 4 header bytes).
      const rawClient = (client as any).sock as net.Socket;
      rawClient.write(new Uint8Array([10, 0]));
      await waitUntil(() => (server as any).rxBuf.byteLength === 2);

      // Intercept sock.write so we can queue a second writer behind writeQueueDepth=1,
      // then fail the first write.
      let writeCalls = 0;
      let firstWriteCb: ((err?: Error | null) => void) | undefined;
      const rawServer = (server as any).sock as net.Socket;
      rawServer.write = ((
        _chunk: unknown,
        cb?: (err?: Error | null) => void,
      ) => {
        writeCalls += 1;
        firstWriteCb = cb;
        return false;
      }) as typeof rawServer.write;

      const firstWrite = server.write(encoder.encode('first'));
      const queuedWrite = server.write(encoder.encode('second'));
      expect(await firstWrite).toBe(true);
      expect(writeCalls).toBe(1);

      const writeErr = new Error('simulated write error');
      firstWriteCb?.(writeErr);

      expect(await queuedWrite).toBe(false);
      expect(writeCalls).toBe(1);
      await server.whenClosed();
      expect(server.isClosed).toBe(true);
      expect(await server.read()).toBeNull();
      expect(errors).toEqual([writeErr]);
    } finally {
      await client.close();
      await server.close();
      await listener.close();
    }
  });

  it('awaits queued socket closure on concurrent listener.close() and ignores post-close errors', async () => {
    const errors: Error[] = [];
    const listener = await FramedTcpListener.listen(0, {
      onError: (err) => errors.push(err),
    });
    const connector = new FramedTcpConnector('127.0.0.1', listener.port);
    let client: FramedTcpSocket | undefined;
    try {
      client = await connector.connect();
      await waitUntil(() => (listener as any).acceptedQ.length === 1);

      const queuedServer = (listener as any).acceptedQ[0] as FramedTcpSocket;
      const rawServer = (listener as any).server as net.Server;
      // Delay queued socket close by installing a stalled write callback.
      const queuedRawSock = (queuedServer as any).sock as net.Socket;
      let releaseWrite: (() => void) | undefined;
      queuedRawSock.write = ((
        _chunk: unknown,
        cb?: (err?: Error | null) => void,
      ) => {
        releaseWrite = () => cb?.(null);
        return false;
      }) as typeof queuedRawSock.write;
      expect(await queuedServer.write(encoder.encode('in-flight'))).toBe(true);

      let firstClosed = false;
      let secondClosed = false;
      const close1 = listener.close().then(() => {
        firstClosed = true;
      });
      const close2 = listener.close().then(() => {
        secondClosed = true;
      });

      await new Promise((r) => setTimeout(r, 10));
      expect(firstClosed).toBe(false);
      expect(secondClosed).toBe(false);

      // Post-close server error events must be ignored.
      rawServer.emit('error', new Error('late server error'));
      expect(listener.lastError).toBeNull();
      expect(errors).toHaveLength(0);

      releaseWrite?.();
      await Promise.all([close1, close2]);
      expect(firstClosed).toBe(true);
      expect(secondClosed).toBe(true);
      expect(queuedServer.isClosed).toBe(true);
    } finally {
      await client?.close();
      await listener.close();
    }
  });
});

describe('FramedTcp Live C++ <-> TypeScript Interop', () => {
  it('connects TS FramedTcpConnector to C++ examples/server and exchanges 5 messages', async () => {
    const serverBin = resolveRunfile('pw_transport/cpp/examples/server');
    if (serverBin === null) return;
    const serverProc = childProcess.spawn(serverBin, ['0'], {
      stdio: ['ignore', 'pipe', 'pipe'],
    });
    let spawnFailed = false;

    try {
      const port = await new Promise<number>((resolve, reject) => {
        let output = '';
        const timer = setTimeout(() => {
          reject(
            new Error(
              `Timed out waiting for C++ server port. Output:\n${output}`,
            ),
          );
        }, 5000);

        const onData = (chunk: Buffer) => {
          output += chunk.toString('utf8');
          const match = /Listening on port (\d+)\r?\n/.exec(output);
          if (match) {
            clearTimeout(timer);
            resolve(Number(match[1]));
          }
        };

        serverProc.stdout.on('data', onData);
        serverProc.stderr.on('data', onData);
        serverProc.once('error', (err) => {
          spawnFailed = true;
          clearTimeout(timer);
          reject(err);
        });
        serverProc.once('exit', (code) => {
          clearTimeout(timer);
          reject(
            new Error(
              `C++ server exited prematurely with code ${code}. Output:\n${output}`,
            ),
          );
        });
      });

      const connector = new FramedTcpConnector('127.0.0.1', port);
      const socket = await connector.connect();
      try {
        for (let i = 1; i <= 5; i++) {
          const msg = `Hello from TS! Message #${i}`;
          expect(await socket.write(encoder.encode(msg))).toBe(true);
          const reply = await socket.read();
          expect(reply).not.toBeNull();
          expect(decoder.decode(reply!)).toBe(`Server ACK for message #${i}`);
        }
      } finally {
        await socket.close();
      }
    } finally {
      if (!spawnFailed) {
        serverProc.kill('SIGTERM');
      }
      await new Promise<void>((resolve) => {
        if (
          spawnFailed ||
          serverProc.exitCode !== null ||
          serverProc.signalCode !== null
        ) {
          resolve();
          return;
        }
        const killTimer = setTimeout(() => {
          serverProc.kill('SIGKILL');
        }, 1000);
        const done = () => {
          clearTimeout(killTimer);
          resolve();
        };
        serverProc.once('exit', done);
        serverProc.once('error', done);
      });
    }
  });

  it('accepts C++ examples/client on TS FramedTcpListener and answers 5 messages', async () => {
    const clientBin = resolveRunfile('pw_transport/cpp/examples/client');
    if (clientBin === null) return;
    const listener = await FramedTcpListener.listen(0, {}, '127.0.0.1');

    const clientProc = childProcess.spawn(clientBin, [String(listener.port)], {
      stdio: ['ignore', 'pipe', 'pipe'],
    });

    try {
      let clientOutput = '';
      clientProc.stdout.on('data', (chunk: Buffer) => {
        clientOutput += chunk.toString('utf8');
      });
      clientProc.stderr.on('data', (chunk: Buffer) => {
        clientOutput += chunk.toString('utf8');
      });

      const serverSocket = await new Promise<ReliableSocket>(
        (resolve, reject) => {
          const timer = setTimeout(() => {
            reject(
              new Error(
                `Timed out waiting for C++ client to connect. Output:\n${clientOutput}`,
              ),
            );
          }, 5000);
          const onError = (err: Error) => {
            clearTimeout(timer);
            reject(err);
          };
          const onExit = (code: number | null) => {
            clearTimeout(timer);
            reject(
              new Error(
                `C++ client exited prematurely with code ${code} before connecting. Output:\n${clientOutput}`,
              ),
            );
          };
          clientProc.once('error', onError);
          clientProc.once('exit', onExit);
          listener.accept().then(
            (sock) => {
              clearTimeout(timer);
              clientProc.off('error', onError);
              clientProc.off('exit', onExit);
              resolve(sock);
            },
            (err) => {
              clearTimeout(timer);
              clientProc.off('error', onError);
              clientProc.off('exit', onExit);
              reject(err);
            },
          );
        },
      );
      try {
        for (let i = 1; i <= 5; i++) {
          const request = await serverSocket.read();
          expect(request).not.toBeNull();
          expect(decoder.decode(request!)).toBe(
            `Hello from client! Message #${i}`,
          );
          expect(
            await serverSocket.write(
              encoder.encode(`Server ACK for message #${i}`),
            ),
          ).toBe(true);
        }
        // Wait for C++ client to close its side after receiving the 5th reply.
        expect(await serverSocket.read()).toBeNull();
      } finally {
        await serverSocket.close();
      }

      const exitCode = await new Promise<number | null>((resolve, reject) => {
        if (clientProc.exitCode !== null) {
          resolve(clientProc.exitCode);
          return;
        }
        const timer = setTimeout(() => {
          reject(
            new Error(
              `Timed out waiting for C++ client exit. Output:\n${clientOutput}`,
            ),
          );
        }, 5000);
        clientProc.once('exit', (code) => {
          clearTimeout(timer);
          resolve(code);
        });
      });

      expect(exitCode).toBe(0);
    } finally {
      if (clientProc.exitCode === null && clientProc.signalCode === null) {
        clientProc.kill('SIGKILL');
      }
      await listener.close();
    }
  });
});
