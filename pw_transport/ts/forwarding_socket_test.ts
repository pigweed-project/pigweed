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
  DEFAULT_MAX_DATAGRAM_SIZE_BYTES,
  ForwardingSocketPair,
} from './forwarding_socket';

const encoder = new TextEncoder();
const decoder = new TextDecoder();

describe('ForwardingSocketPair', () => {
  it('forwards datagrams bidirectionally with unbounded default queue and handles empty datagrams', async () => {
    const pair = new ForwardingSocketPair();
    expect(pair.first.maxWriteMessageSizeBytes).toBe(
      DEFAULT_MAX_DATAGRAM_SIZE_BYTES,
    );
    expect(pair.second.maxReadMessageSizeBytes).toBe(
      DEFAULT_MAX_DATAGRAM_SIZE_BYTES,
    );

    expect(await pair.first.write(encoder.encode('hello'))).toBe(true);
    expect(await pair.first.write(new Uint8Array(0))).toBe(true);
    expect(await pair.first.write(encoder.encode('third'))).toBe(true);

    const msg1 = await pair.second.read();
    expect(msg1).not.toBeNull();
    expect(decoder.decode(msg1!)).toBe('hello');

    const empty = await pair.second.read();
    expect(empty).not.toBeNull();
    expect(empty!.byteLength).toBe(0);

    const msg3 = await pair.second.read();
    expect(msg3).not.toBeNull();
    expect(decoder.decode(msg3!)).toBe('third');

    expect(await pair.second.write(encoder.encode('world'))).toBe(true);
    const reply = await pair.first.read();
    expect(reply).not.toBeNull();
    expect(decoder.decode(reply!)).toBe('world');
  });

  it('supports asymmetric max message sizes per direction', async () => {
    const pair = ForwardingSocketPair.create({
      maxFirstToSecondSizeBytes: 64,
      maxSecondToFirstSizeBytes: 32,
    });

    expect(pair.first.maxWriteMessageSizeBytes).toBe(64);
    expect(pair.second.maxReadMessageSizeBytes).toBe(64);
    expect(pair.second.maxWriteMessageSizeBytes).toBe(32);
    expect(pair.first.maxReadMessageSizeBytes).toBe(32);

    await expect(pair.first.write(new Uint8Array(65))).rejects.toThrow(
      RangeError,
    );
    await expect(pair.second.write(new Uint8Array(33))).rejects.toThrow(
      RangeError,
    );

    expect(await pair.first.write(new Uint8Array(64))).toBe(true);
    expect(await pair.second.write(new Uint8Array(32))).toBe(true);
  });

  it('rejects invalid queueDepth <= 0 or non-integer, and accepts null', () => {
    expect(() => new ForwardingSocketPair({ queueDepth: 0 })).toThrow(
      RangeError,
    );
    expect(() => new ForwardingSocketPair({ queueDepth: -2 })).toThrow(
      RangeError,
    );
    expect(() => new ForwardingSocketPair({ queueDepth: 1.5 })).toThrow(
      RangeError,
    );
    expect(() => new ForwardingSocketPair({ queueDepth: null })).not.toThrow();
  });

  it('enforces opt-in queueDepth backpressure (1 and N) and wakes writers on peer read', async () => {
    const pair1 = new ForwardingSocketPair({ queueDepth: 1 });
    expect(await pair1.first.write(encoder.encode('a'))).toBe(true);
    let w2Done = false;
    const w2 = pair1.first.write(encoder.encode('b')).then((ok) => {
      w2Done = true;
      return ok;
    });
    await new Promise((r) => setTimeout(r, 0));
    expect(w2Done).toBe(false);
    expect(decoder.decode((await pair1.second.read())!)).toBe('a');
    expect(await w2).toBe(true);
    expect(decoder.decode((await pair1.second.read())!)).toBe('b');

    const pair = new ForwardingSocketPair({ queueDepth: 2 });

    expect(await pair.first.write(encoder.encode('one!'))).toBe(true);
    expect(await pair.first.write(encoder.encode('two!'))).toBe(true);

    // Queue a 3rd write that blocks until second reads a datagram.
    let w3Resolved = false;
    const w3Promise = pair.first.write(encoder.encode('thre')).then((ok) => {
      w3Resolved = true;
      return ok;
    });

    await new Promise((r) => setTimeout(r, 0));
    expect(w3Resolved).toBe(false);

    const rx1 = await pair.second.read();
    expect(decoder.decode(rx1!)).toBe('one!');

    expect(await w3Promise).toBe(true);
    expect(w3Resolved).toBe(true);
    expect(decoder.decode((await pair.second.read())!)).toBe('two!');
    expect(decoder.decode((await pair.second.read())!)).toBe('thre');
  });

  it('supports drain-on-peer-close while failing writes with false', async () => {
    const pair = new ForwardingSocketPair({ queueDepth: 3 });

    expect(await pair.first.write(encoder.encode('one'))).toBe(true);
    expect(await pair.first.write(encoder.encode('two'))).toBe(true);

    // Fill second's outbound capacity and queue a pending writer on second before first closes.
    expect(await pair.second.write(encoder.encode('in-flight-1'))).toBe(true);
    expect(await pair.second.write(encoder.encode('in-flight-2'))).toBe(true);
    expect(await pair.second.write(encoder.encode('in-flight-3'))).toBe(true);
    const pendingSecondWrite = pair.second.write(encoder.encode('blocked'));

    let secondClosed = false;
    const secondClosedPromise = pair.second.whenClosed().then(() => {
      secondClosed = true;
    });

    // Close first: first discards its unread inbound ("in-flight-1..3") and closes immediately.
    await pair.first.close();
    expect(pair.first.isClosed).toBe(true);

    // Second still has 2 unread datagrams, so it remains open!
    expect(pair.second.isOpen).toBe(true);
    expect(secondClosed).toBe(false);

    // Pending and new writes on second resolve to false while draining.
    expect(await pendingSecondWrite).toBe(false);
    expect(await pair.second.write(encoder.encode('dropped'))).toBe(false);

    // Drain the 2 unread datagrams from second.
    const d1 = await pair.second.read();
    expect(decoder.decode(d1!)).toBe('one');
    expect(pair.second.isOpen).toBe(true);

    const d2 = await pair.second.read();
    expect(decoder.decode(d2!)).toBe('two');

    // Draining the last datagram marks second closed!
    await secondClosedPromise;
    expect(pair.second.isClosed).toBe(true);
    expect(await pair.second.read()).toBeNull();
    expect(await pair.second.write(encoder.encode('after-close'))).toBe(false);
  });

  it('discards unread inbound datagrams immediately on local close()', async () => {
    const pair = new ForwardingSocketPair();
    expect(await pair.first.write(encoder.encode('unread-1'))).toBe(true);
    expect(await pair.first.write(encoder.encode('unread-2'))).toBe(true);

    // Local close on second discards its unread inbound datagrams.
    await pair.second.close();
    expect(pair.second.isClosed).toBe(true);
    expect(await pair.second.read()).toBeNull();
    expect(pair.first.isClosed).toBe(true);
  });

  it('closes both endpoints immediately when pair.close() is called', async () => {
    const pair = new ForwardingSocketPair();
    expect(await pair.first.write(encoder.encode('to-second'))).toBe(true);
    expect(await pair.second.write(encoder.encode('to-first'))).toBe(true);

    await pair.close();
    expect(pair.first.isClosed).toBe(true);
    expect(pair.second.isClosed).toBe(true);
    expect(await pair.first.read()).toBeNull();
    expect(await pair.second.read()).toBeNull();
  });
});
