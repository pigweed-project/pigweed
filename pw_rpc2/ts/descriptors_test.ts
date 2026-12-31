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
  DescriptorProto,
  FileDescriptorProto,
  FileDescriptorSet,
  MethodDescriptorProto,
  ServiceDescriptorProto,
} from 'google-protobuf/google/protobuf/descriptor_pb';
import { ProtoCollection } from 'pigweedjs/protos/collection';
import {
  EchoMessage,
  RepeatRequest,
} from 'pigweedjs/protos/pw_rpc2/cpp/examples/echo/echo_pb';
import {
  EchoRequest,
  EchoResponse,
} from 'pigweedjs/protos/pw_rpc2/pw_rpc2_test_pb';
import { ProtoCollection as BaseProtoCollection } from 'pigweedjs/pw_protobuf_compiler';

import {
  defineService,
  isClientStreaming,
  isServerStreaming,
  jspbCodec,
  MethodType,
  RAW_CODEC,
  ServiceRegistry,
} from './descriptors';
import { hash65599, rpcId } from './hash';
import { PayloadDecodeError, RpcStatus } from './status';

describe('rpcId / hash65599', () => {
  it('computes exact 32-bit unsigned 65599 hashes matching C++ and Python', () => {
    expect(rpcId('')).toBe(0);
    expect(hash65599('')).toBe(0);

    expect(rpcId('examples.Echo')).toBe(0x5393a9a3);
    expect(rpcId('Echo')).toBe(0x8b470ee9);
    expect(rpcId('Repeat')).toBe(0xcb8fec61);
    expect(rpcId('Collect')).toBe(0xf5a512bd);
    expect(rpcId('EchoStream')).toBe(0x8f16e00f);

    expect(rpcId('pw.rpc2.test.TestEcho')).toBe(0xfe6fe65c);
    expect(rpcId('EchoUnary')).toBe(0x8ba299df);
    expect(rpcId('CountUpServerStream')).toBe(0xc9ab4726);
    expect(rpcId('AccumulateClientStream')).toBe(0xa0c83643);
    expect(rpcId('EchoBidiStream')).toBe(0xaeb7023f);

    // Long string exercising 32-bit Math.imul wrap-around:
    expect(rpcId('a'.repeat(100))).toBe(0x585183e4);

    // Non-ASCII strings hash UTF-8 bytes rather than UTF-16 code units:
    // 'é' is U+00E9 -> UTF-8 [0xc3, 0xa9] (2 bytes).
    const utf8Expected =
      (2 +
        Math.imul(65599, 0xc3) +
        Math.imul(Math.imul(65599, 65599), 0xa9)) >>>
      0;
    expect(hash65599('é')).toBe(utf8Expected);
  });
});

describe('MethodType streaming helpers', () => {
  it('identifies client and server streaming bits accurately', () => {
    expect(isClientStreaming(MethodType.UNARY)).toBe(false);
    expect(isServerStreaming(MethodType.UNARY)).toBe(false);

    expect(isClientStreaming(MethodType.SERVER_STREAMING)).toBe(false);
    expect(isServerStreaming(MethodType.SERVER_STREAMING)).toBe(true);

    expect(isClientStreaming(MethodType.CLIENT_STREAMING)).toBe(true);
    expect(isServerStreaming(MethodType.CLIENT_STREAMING)).toBe(false);

    expect(isClientStreaming(MethodType.BIDIRECTIONAL_STREAMING)).toBe(true);
    expect(isServerStreaming(MethodType.BIDIRECTIONAL_STREAMING)).toBe(true);
  });
});

describe('RAW_CODEC and jspbCodec', () => {
  it('passes Uint8Array payloads through RAW_CODEC unchanged', () => {
    const bytes = new Uint8Array([1, 2, 3, 4]);
    expect(RAW_CODEC.encode(bytes)).toBe(bytes);
    expect(RAW_CODEC.decode(bytes)).toBe(bytes);
  });

  it('encodes and decodes JSPB messages and throws PayloadDecodeError on corrupt wire data', () => {
    const echoCodec = jspbCodec(EchoMessage);
    const msg = new EchoMessage();
    msg.setMsg('hello pigweed');

    const wire = echoCodec.encode(msg);
    expect(wire.byteLength).toBeGreaterThan(0);

    const decoded = echoCodec.decode(wire);
    expect(decoded.getMsg()).toBe('hello pigweed');

    const repeatCodec = jspbCodec(RepeatRequest);
    const repeat = new RepeatRequest();
    repeat.setMsg('ping');
    repeat.setCount(3);
    const decodedRepeat = repeatCodec.decode(repeatCodec.encode(repeat));
    expect(decodedRepeat.getMsg()).toBe('ping');
    expect(decodedRepeat.getCount()).toBe(3);

    // Corrupt protobuf wire data (invalid wire type 7 in tag byte 0x0f):
    const corrupt = new Uint8Array([0x0f, 0xff, 0xff]);
    try {
      echoCodec.decode(corrupt);
      fail('Expected PayloadDecodeError');
    } catch (err) {
      expect(err).toBeInstanceOf(PayloadDecodeError);
      expect((err as PayloadDecodeError).status).toBe(RpcStatus.DATA_ERROR);
      expect((err as PayloadDecodeError).cause).toBeDefined();
    }

    // Passing non-JSPB values to encode throws TypeError synchronously (not PayloadDecodeError):
    expect(() => echoCodec.encode(null as any)).toThrow(TypeError);
    expect(() => echoCodec.encode(undefined as any)).toThrow(TypeError);
    expect(() => echoCodec.encode({ msg: 'plain' } as any)).toThrow(TypeError);
    expect(() => RAW_CODEC.encode(null as any)).toThrow(TypeError);

    // Internal serializeBinary failure is wrapped in PayloadDecodeError with cause preserved:
    const serializeBoom = new Error('serialize failed');
    const brokenMsg = {
      serializeBinary() {
        throw serializeBoom;
      },
    } as unknown as EchoMessage;
    try {
      echoCodec.encode(brokenMsg);
      fail('Expected PayloadDecodeError');
    } catch (err) {
      expect(err).toBeInstanceOf(PayloadDecodeError);
      expect((err as PayloadDecodeError).cause).toBe(serializeBoom);
    }
  });
});

describe('defineService and ServiceRegistry', () => {
  it('defines services manually and looks up methods by ID and name', () => {
    const echoService = defineService('examples.Echo', [
      {
        name: 'Echo',
        type: MethodType.UNARY,
        requestCodec: jspbCodec(EchoMessage),
        responseCodec: jspbCodec(EchoMessage),
      },
      {
        name: 'Repeat',
        type: MethodType.SERVER_STREAMING,
        requestCodec: jspbCodec(RepeatRequest),
        responseCodec: jspbCodec(EchoMessage),
      },
      {
        name: 'Collect',
        type: MethodType.CLIENT_STREAMING,
        requestCodec: jspbCodec(EchoMessage),
        responseCodec: jspbCodec(EchoMessage),
      },
      {
        name: 'EchoStream',
        type: MethodType.BIDIRECTIONAL_STREAMING,
        requestCodec: RAW_CODEC,
        responseCodec: RAW_CODEC,
      },
    ]);

    expect(echoService.name).toBe('examples.Echo');
    expect(echoService.id).toBe(0x5393a9a3);
    expect(echoService.methods.size).toBe(4);

    const echoMethod = echoService.getMethodByName('Echo')!;
    expect(echoMethod).toBeDefined();
    expect(echoMethod.id).toBe(0x8b470ee9);
    expect(echoMethod.type).toBe(MethodType.UNARY);
    expect(echoMethod.clientStreaming).toBe(false);
    expect(echoMethod.serverStreaming).toBe(false);
    expect(echoService.getMethod(0x8b470ee9)).toBe(echoMethod);

    const registry = new ServiceRegistry();
    registry.register(echoService);
    expect(registry.getService(0x5393a9a3)).toBe(echoService);
    expect(registry.getServiceByName('examples.Echo')).toBe(echoService);
    expect(registry.getMethod(0x5393a9a3, 0x8b470ee9)).toBe(echoMethod);
    expect(registry.getMethodByName('examples.Echo', 'Repeat')?.type).toBe(
      MethodType.SERVER_STREAMING,
    );
  });

  it('loads examples.Echo and pw.rpc2.test.TestEcho from ProtoCollection', () => {
    const registry = ServiceRegistry.fromProtoCollection(new ProtoCollection());

    // 1. Verify examples.Echo
    const echoService = registry.getServiceByName('examples.Echo');
    expect(echoService).toBeDefined();
    expect(echoService!.id).toBe(0x5393a9a3);
    expect(registry.getService(0x5393a9a3)).toBe(echoService);
    expect(echoService!.methods.size).toBe(4);

    const echo = echoService!.getMethodByName('Echo')!;
    expect(echo.id).toBe(0x8b470ee9);
    expect(echo.type).toBe(MethodType.UNARY);
    expect(echo.clientStreaming).toBe(false);
    expect(echo.serverStreaming).toBe(false);
    expect(echo.requestType).toBe(EchoMessage);
    expect(echo.responseType).toBe(EchoMessage);

    const repeat = echoService!.getMethodByName('Repeat')!;
    expect(repeat.id).toBe(0xcb8fec61);
    expect(repeat.type).toBe(MethodType.SERVER_STREAMING);
    expect(repeat.clientStreaming).toBe(false);
    expect(repeat.serverStreaming).toBe(true);
    expect(repeat.requestType).toBe(RepeatRequest);
    expect(repeat.responseType).toBe(EchoMessage);

    const collect = echoService!.getMethodByName('Collect')!;
    expect(collect.id).toBe(0xf5a512bd);
    expect(collect.type).toBe(MethodType.CLIENT_STREAMING);
    expect(collect.clientStreaming).toBe(true);
    expect(collect.serverStreaming).toBe(false);
    expect(collect.requestType).toBe(EchoMessage);
    expect(collect.responseType).toBe(EchoMessage);

    const echoStream = echoService!.getMethodByName('EchoStream')!;
    expect(echoStream.id).toBe(0x8f16e00f);
    expect(echoStream.type).toBe(MethodType.BIDIRECTIONAL_STREAMING);
    expect(echoStream.clientStreaming).toBe(true);
    expect(echoStream.serverStreaming).toBe(true);
    expect(echoStream.requestType).toBe(EchoMessage);
    expect(echoStream.responseType).toBe(EchoMessage);

    // Round-trip a message through the resolved codec:
    const reqMsg = new EchoMessage();
    reqMsg.setMsg('proto collection codec test');
    const encoded = echo.requestCodec.encode(reqMsg);
    const decoded = echo.responseCodec.decode(encoded) as EchoMessage;
    expect(decoded.getMsg()).toBe('proto collection codec test');

    // 2. Verify pw.rpc2.test.TestEcho
    const testEchoService = registry.getServiceByName('pw.rpc2.test.TestEcho');
    expect(testEchoService).toBeDefined();
    expect(testEchoService!.id).toBe(0xfe6fe65c);
    expect(testEchoService!.methods.size).toBe(4);

    const echoUnary = testEchoService!.getMethodByName('EchoUnary')!;
    expect(echoUnary.id).toBe(0x8ba299df);
    expect(echoUnary.type).toBe(MethodType.UNARY);
    expect(echoUnary.requestType).toBe(EchoRequest);
    expect(echoUnary.responseType).toBe(EchoResponse);

    const countUp = testEchoService!.getMethodByName('CountUpServerStream')!;
    expect(countUp.id).toBe(0xc9ab4726);
    expect(countUp.type).toBe(MethodType.SERVER_STREAMING);

    const accumulate = testEchoService!.getMethodByName(
      'AccumulateClientStream',
    )!;
    expect(accumulate.id).toBe(0xa0c83643);
    expect(accumulate.type).toBe(MethodType.CLIENT_STREAMING);

    const bidi = testEchoService!.getMethodByName('EchoBidiStream')!;
    expect(bidi.id).toBe(0xaeb7023f);
    expect(bidi.type).toBe(MethodType.BIDIRECTIONAL_STREAMING);
  });

  it('builds a null-prototype RPC tree with PascalCase names and empty-package root mounting', () => {
    const registry = new ServiceRegistry([
      defineService('pkg.sub.Greeter', [{ name: 'SayHello' }]),
      defineService('RootService', [{ name: 'PingPong' }]),
    ]);

    const tree = registry.buildRpcTree((method) => method.id);
    expect(Object.getPrototypeOf(tree)).toBeNull();
    expect(Object.getPrototypeOf(tree.pkg)).toBeNull();
    expect(Object.getPrototypeOf(tree.pkg.sub)).toBeNull();
    expect(Object.getPrototypeOf(tree.pkg.sub.Greeter)).toBeNull();
    expect(Object.getPrototypeOf(tree.RootService)).toBeNull();

    expect(tree.pkg.sub.Greeter.SayHello).toBe(rpcId('SayHello'));
    expect(tree.RootService.PingPong).toBe(rpcId('PingPong'));
    expect('toString' in tree).toBe(false);
    expect('constructor' in tree).toBe(false);
  });

  it('throws on namespace/leaf collisions in buildRpcTree', () => {
    const methodThenNamespace = new ServiceRegistry([
      defineService('pkg.Foo', [{ name: 'Bar' }]),
      defineService('pkg.Foo.Bar', [{ name: 'Baz' }]),
    ]);
    expect(() => methodThenNamespace.buildRpcTree((m) => m.id)).toThrow(
      /collision/i,
    );

    const namespaceThenMethod = new ServiceRegistry([
      defineService('pkg.Foo.Bar', [{ name: 'Baz' }]),
      defineService('pkg.Foo', [{ name: 'Bar' }]),
    ]);
    expect(() => namespaceThenMethod.buildRpcTree((m) => m.id)).toThrow(
      /collision/i,
    );
  });

  it('resolves messages from package-less proto files in fromProtoCollection', () => {
    const msgDesc = new DescriptorProto();
    msgDesc.setName('EchoMessage');
    const methodDesc = new MethodDescriptorProto();
    methodDesc.setName('Ping');
    methodDesc.setInputType('.EchoMessage');
    methodDesc.setOutputType('.EchoMessage');
    const svcDesc = new ServiceDescriptorProto();
    svcDesc.setName('RootEcho');
    svcDesc.addMethod(methodDesc);
    const fileDesc = new FileDescriptorProto();
    fileDesc.setName('root.proto');
    fileDesc.setPackage('');
    fileDesc.addMessageType(msgDesc);
    fileDesc.addService(svcDesc);
    const fds = new FileDescriptorSet();
    fds.addFile(fileDesc);

    const collection = new BaseProtoCollection(fds, {
      'root.proto': { EchoMessage },
    });
    const registry = ServiceRegistry.fromProtoCollection(collection);
    const ping = registry.getMethodByName('RootEcho', 'Ping');
    expect(ping).toBeDefined();
    expect(ping?.requestType).toBe(EchoMessage);
    expect(ping?.responseType).toBe(EchoMessage);
  });
});
