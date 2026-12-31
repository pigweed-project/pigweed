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

import './jspb_bootstrap';

import type { Message } from 'google-protobuf';
import type {
  MethodDescriptorProto,
  ServiceDescriptorProto,
} from 'google-protobuf/google/protobuf/descriptor_pb';
import type {
  MessageCreator,
  ProtoCollection,
} from 'pigweedjs/pw_protobuf_compiler';

import { rpcId } from './hash';
import { PayloadDecodeError } from './status';

/** Streaming cardinality of a `pw_rpc2` method. */
export enum MethodType {
  UNARY = 0,
  SERVER_STREAMING = 1,
  CLIENT_STREAMING = 2,
  BIDIRECTIONAL_STREAMING = 3,
}

/** Returns `true` if the server sends a stream of responses for `t`. */
export const isServerStreaming = (t: MethodType): boolean => (t & 0b01) !== 0;
/** Returns `true` if the client sends a stream of requests for `t`. */
export const isClientStreaming = (t: MethodType): boolean => (t & 0b10) !== 0;

/** Combines client/server streaming flags into a {@link MethodType}. */
export function methodTypeFromStreaming(
  clientStreaming: boolean,
  serverStreaming: boolean,
): MethodType {
  return ((clientStreaming ? 0b10 : 0) |
    (serverStreaming ? 0b01 : 0)) as MethodType;
}

/** Bidirectional serializer/deserializer between TypeScript values and wire bytes. */
export interface MessageCodec<T> {
  encode(message: T): Uint8Array;
  decode(bytes: Uint8Array): T;
}

/** Constructor type for a `google-protobuf` (JSPB) message class. */
export type JspbMessageCtor<T extends Message = Message> = (new () => T) & {
  deserializeBinary?: (bytes: Uint8Array) => T;
};

function isUint8Array(v: unknown): v is Uint8Array {
  return (
    v instanceof Uint8Array ||
    Object.prototype.toString.call(v) === '[object Uint8Array]'
  );
}

/** Identity codec that passes raw `Uint8Array` payloads through unchanged. */
export const RAW_CODEC: MessageCodec<Uint8Array> = {
  encode: (m: Uint8Array) => {
    if (!isUint8Array(m)) {
      throw new TypeError('Expected Uint8Array payload to encode');
    }
    return m;
  },
  decode: (b: Uint8Array) => {
    if (!isUint8Array(b)) {
      throw new TypeError('Expected Uint8Array payload to decode');
    }
    return b;
  },
};

function wrapCodecError<R>(fn: () => R): R {
  try {
    return fn();
  } catch (err) {
    if (err instanceof PayloadDecodeError) {
      throw err;
    }
    throw new PayloadDecodeError(
      err instanceof Error ? err.message : String(err),
      { cause: err },
    );
  }
}

/** Creates a {@link MessageCodec} wrapping a JSPB message constructor. */
export function jspbCodec<T extends Message = Message>(
  ctor: JspbMessageCtor<T> | MessageCreator,
): MessageCodec<T> {
  const deserialize = (ctor as { deserializeBinary?: (b: Uint8Array) => T })
    .deserializeBinary;
  if (typeof deserialize !== 'function') {
    throw new TypeError('Missing static deserializeBinary(bytes) method');
  }
  return {
    encode: (m: T) => {
      if (
        m === null ||
        m === undefined ||
        typeof (m as { serializeBinary?: unknown }).serializeBinary !==
          'function'
      ) {
        throw new TypeError(
          'Expected a JSPB Message instance with a serializeBinary() method',
        );
      }
      return wrapCodecError(() => (m as any).serializeBinary());
    },
    decode: (b: Uint8Array) => {
      if (!isUint8Array(b)) {
        throw new TypeError('Expected Uint8Array payload to decode');
      }
      return wrapCodecError(() => deserialize.call(ctor, b));
    },
  };
}

/** Input specification for constructing a {@link MethodDescriptor}. */
export interface MethodDefinition<Req = any, Resp = any> {
  name: string;
  id?: number;
  type?: MethodType;
  clientStreaming?: boolean;
  serverStreaming?: boolean;
  requestCodec?: MessageCodec<Req>;
  responseCodec?: MessageCodec<Resp>;
  requestType?: JspbMessageCtor<any> | MessageCreator;
  responseType?: JspbMessageCtor<any> | MessageCreator;
  protoDescriptor?: MethodDescriptorProto;
}

/** Metadata, wire ID, streaming type, and codecs for a single RPC method. */
export class MethodDescriptor<Req = any, Resp = any> {
  readonly name: string;
  readonly id: number;
  readonly type: MethodType;
  readonly clientStreaming: boolean;
  readonly serverStreaming: boolean;
  readonly requestCodec: MessageCodec<Req>;
  readonly responseCodec: MessageCodec<Resp>;
  readonly requestType?: JspbMessageCtor<any> | MessageCreator;
  readonly responseType?: JspbMessageCtor<any> | MessageCreator;
  readonly protoDescriptor?: MethodDescriptorProto;
  readonly service?: ServiceDescriptor;

  constructor(def: MethodDefinition<Req, Resp>, service?: ServiceDescriptor) {
    this.name = def.name;
    this.id = def.id !== undefined ? def.id >>> 0 : rpcId(def.name);
    this.type =
      def.type ??
      methodTypeFromStreaming(
        Boolean(def.clientStreaming),
        Boolean(def.serverStreaming),
      );
    this.clientStreaming = isClientStreaming(this.type);
    this.serverStreaming = isServerStreaming(this.type);
    this.requestType = def.requestType;
    this.responseType = def.responseType;
    this.requestCodec =
      def.requestCodec ??
      ((def.requestType ? jspbCodec(def.requestType) : RAW_CODEC) as any);
    this.responseCodec =
      def.responseCodec ??
      ((def.responseType ? jspbCodec(def.responseType) : RAW_CODEC) as any);
    this.protoDescriptor = def.protoDescriptor;
    this.service = service;
  }

  /** Builds a {@link MethodDescriptor} from a protobuf `MethodDescriptorProto`. */
  static fromProtoDescriptor(
    desc: MethodDescriptorProto,
    protos: ProtoCollection,
    service?: ServiceDescriptor,
    svcName = service?.name,
  ): MethodDescriptor {
    const name = desc.getName() ?? '';
    const qual = svcName ? `${svcName}.${name}` : name;
    const inName = (desc.getInputType() ?? '').replace(/^\./, '');
    const outName = (desc.getOutputType() ?? '').replace(/^\./, '');
    const requestType =
      protos.getMessageCreator(inName) ??
      protos.getMessageCreator(`.${inName}`);
    const responseType =
      protos.getMessageCreator(outName) ??
      protos.getMessageCreator(`.${outName}`);
    if (!requestType) {
      throw new Error(`Unknown request message '${inName}' for '${qual}'`);
    }
    if (!responseType) {
      throw new Error(`Unknown response message '${outName}' for '${qual}'`);
    }
    return new MethodDescriptor(
      {
        name,
        type: methodTypeFromStreaming(
          Boolean(desc.getClientStreaming()),
          Boolean(desc.getServerStreaming()),
        ),
        requestType,
        responseType,
        requestCodec: jspbCodec(requestType),
        responseCodec: jspbCodec(responseType),
        protoDescriptor: desc,
      },
      service,
    );
  }
}

/** Metadata, wire ID, and method lookup tables for a single RPC service. */
export class ServiceDescriptor {
  readonly name: string;
  readonly id: number;
  readonly methods: ReadonlyMap<number, MethodDescriptor>;
  readonly methodsByName: ReadonlyMap<string, MethodDescriptor>;

  constructor(
    name: string,
    methods: Iterable<MethodDefinition | MethodDescriptor>,
    id?: number,
  ) {
    this.name = name;
    this.id = id !== undefined ? id >>> 0 : rpcId(name);
    const byId = new Map<number, MethodDescriptor>();
    const byName = new Map<string, MethodDescriptor>();

    for (const item of methods) {
      const m =
        item instanceof MethodDescriptor && item.service === this
          ? item
          : new MethodDescriptor(item, this);
      const prev = byId.get(m.id);
      if (prev !== undefined) {
        throw new Error(`Method ID collision: '${prev.name}' and '${m.name}'`);
      }
      if (byName.has(m.name)) {
        throw new Error(`Duplicate method '${m.name}' in '${this.name}'`);
      }
      byId.set(m.id, m);
      byName.set(m.name, m);
    }
    this.methods = byId;
    this.methodsByName = byName;
  }

  /** Returns the method with the given 32-bit wire ID, if present. */
  getMethod(id: number) {
    return this.methods.get(id >>> 0);
  }
  /** Returns the method with the given proto name, if present. */
  getMethodByName(name: string) {
    return this.methodsByName.get(name);
  }

  /** Builds a {@link ServiceDescriptor} from a protobuf `ServiceDescriptorProto`. */
  static fromProtoDescriptor(
    desc: ServiceDescriptorProto,
    protos: ProtoCollection,
    pkg = '',
  ): ServiceDescriptor {
    const svc = desc.getName() ?? '';
    const full = pkg ? `${pkg}.${svc}` : svc;
    return new ServiceDescriptor(
      full,
      desc
        .getMethodList()
        .map((m) =>
          MethodDescriptor.fromProtoDescriptor(m, protos, undefined, full),
        ),
    );
  }
}

/** Map of method names to partial {@link MethodDefinition} objects. */
export type MethodDefinitionMap = Readonly<
  Record<string, Omit<MethodDefinition, 'name'> & { name?: string }>
>;

/** Convenience helper for constructing a {@link ServiceDescriptor} from a list or map. */
export function defineService(
  name: string,
  methods: ReadonlyArray<MethodDefinition> | MethodDefinitionMap,
): ServiceDescriptor {
  const list = Array.isArray(methods)
    ? methods
    : Object.entries(methods).map(([k, v]) => ({ ...v, name: v.name ?? k }));
  return new ServiceDescriptor(name, list);
}

/**
 * Registry of {@link ServiceDescriptor} instances indexed by both name and
 * 32-bit wire ID, rejecting duplicate names and hash collisions.
 */
export class ServiceRegistry {
  private readonly byId = new Map<number, ServiceDescriptor>();
  private readonly byName = new Map<string, ServiceDescriptor>();

  constructor(services: Iterable<ServiceDescriptor> = []) {
    for (const service of services) this.register(service);
  }

  get size(): number {
    return this.byId.size;
  }
  get services(): IterableIterator<ServiceDescriptor> {
    return this.byId.values();
  }

  /** Registers a service, returning `this` for chaining. */
  register(service: ServiceDescriptor): this {
    const prevByName = this.byName.get(service.name);
    if (prevByName !== undefined && prevByName !== service) {
      throw new Error(`Duplicate service registration: '${service.name}'`);
    }
    const prevById = this.byId.get(service.id);
    if (prevById !== undefined && prevById !== service) {
      throw new Error(
        `Service ID collision: '${prevById.name}' and '${service.name}'`,
      );
    }
    this.byId.set(service.id, service);
    this.byName.set(service.name, service);
    return this;
  }

  getService(id: number) {
    return this.byId.get(id >>> 0);
  }
  getById(id: number) {
    return this.getService(id);
  }
  getServiceByName(name: string) {
    return this.byName.get(name);
  }
  getByName(name: string) {
    return this.getServiceByName(name);
  }
  getMethod(serviceId: number, methodId: number) {
    return this.getService(serviceId)?.getMethod(methodId);
  }
  getMethodByName(serviceName: string, methodName: string) {
    return this.getServiceByName(serviceName)?.getMethodByName(methodName);
  }

  /**
   * Builds a nested lookup tree keyed by package segments, service name, and
   * proto PascalCase method name (with empty-package services mounted directly
   * on the root). Every object node uses a `null` prototype (`Object.create(null)`).
   */
  buildRpcTree<T>(
    createCaller: (method: MethodDescriptor) => T,
  ): Record<string, any> {
    const root: Record<string, any> = Object.create(null);
    const namespaces = new WeakSet<object>([root]);
    for (const service of this.byId.values()) {
      const parts = service.name.split('.').filter((part) => part.length > 0);
      if (parts.length === 0) {
        continue;
      }
      let cursor = root;
      for (let i = 0; i < parts.length; i++) {
        const part = parts[i];
        const existing = cursor[part];
        if (existing === undefined) {
          const next: Record<string, any> = Object.create(null);
          namespaces.add(next);
          cursor[part] = next;
          cursor = next;
        } else if (
          typeof existing === 'object' &&
          existing !== null &&
          namespaces.has(existing)
        ) {
          cursor = existing;
        } else {
          throw new Error(
            `RPC tree collision at '${parts.slice(0, i + 1).join('.')}'`,
          );
        }
      }
      for (const method of service.methodsByName.values()) {
        if (cursor[method.name] !== undefined) {
          throw new Error(
            `RPC tree collision at '${parts.join('.')}.${method.name}'`,
          );
        }
        cursor[method.name] = createCaller(method);
      }
    }
    return root;
  }

  /** Populates a {@link ServiceRegistry} from all services in a {@link ProtoCollection}. */
  static fromProtoCollection(protos: ProtoCollection): ServiceRegistry {
    const registry = new ServiceRegistry();
    for (const file of protos.fileDescriptorSet.getFileList()) {
      const pkg = file.getPackage() ?? '';
      for (const svc of file.getServiceList()) {
        registry.register(
          ServiceDescriptor.fromProtoDescriptor(svc, protos, pkg),
        );
      }
    }
    return registry;
  }
}
