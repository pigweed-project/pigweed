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

export {
  HandshakeError,
  PacketDecodeError,
  PayloadDecodeError,
  RpcError,
  RpcStatus,
  rpcStatusName,
} from './status';
export {
  CloseMode,
  CodeOrigin,
  COMMON_PACKET_HEADER_SIZE_BYTES,
  ERROR_PACKET_HEADER_SIZE_BYTES,
  isClientError,
  isServerError,
  isValidPacketType,
  Packet,
  PacketFlag,
  packetHeaderSize,
  PacketType,
  ProtocolError,
  protocolErrorToRpcStatus,
  START_PACKET_HEADER_SIZE_BYTES,
} from './packet';
export type { PacketInit } from './packet';
export {
  DEFAULT_HANDSHAKE_TIMEOUT_MS,
  HANDSHAKE_MAGIC,
  HANDSHAKE_WIRE_SIZE_BYTES,
  HandshakePacket,
  HandshakeType,
  performClientHandshake,
  performServerHandshake,
  PROTOCOL_VERSION,
} from './handshake';
export type { DecodedHandshakePacket, HandshakeOptions } from './handshake';
export { hash65599, rpcId } from './hash';
export {
  defineService,
  isClientStreaming,
  isServerStreaming,
  jspbCodec,
  MethodDescriptor,
  MethodType,
  methodTypeFromStreaming,
  RAW_CODEC,
  ServiceDescriptor,
  ServiceRegistry,
} from './descriptors';
export type {
  JspbMessageCtor,
  MessageCodec,
  MethodDefinition,
  MethodDefinitionMap,
} from './descriptors';
