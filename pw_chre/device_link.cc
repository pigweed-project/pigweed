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

#define PW_LOG_MODULE_NAME "CHRE_DL"

#include "pw_chre/device_link.h"

#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "chre/util/message_proxy_transport.h"
#include "chre/util/system/message_common.h"
#include "pw_allocator/allocator.h"
#include "pw_allocator/unique_ptr.h"
#include "pw_bytes/span.h"
#include "pw_log/log.h"

namespace pw::chre {
namespace {

using ::chre::message::EndpointId;
using ::chre::message::MessageHubId;

// Broadcast announcements do not target a specific remote hub. The receiver
// keys registration on header.srcHub and ignores header.dstHub.
constexpr MessageHubId kUnaddressed = ::chre::message::MESSAGE_HUB_ID_INVALID;

}  // namespace

DeviceLink::DeviceLink(PeerRole role,
                       MessageHubId local_hub_id,
                       TxByteSender tx_sender,
                       pw::Allocator& allocator)
    : role_(role),
      local_hub_id_(local_hub_id),
      tx_sender_(std::move(tx_sender)),
      allocator_(allocator) {}

DeviceLink::PeerRole DeviceLink::getPeerRole() const { return role_; }

bool DeviceLink::CheckTxSender() const {
  if (!tx_sender_) {
    PW_LOG_ERROR("DeviceLink: no TxByteSender configured; dropping packet");
    return false;
  }
  return true;
}

bool DeviceLink::Send(pw::UniquePtr<std::byte[]> packet, size_t size) {
  if (!CheckTxSender()) {
    return false;
  }
  if (packet == nullptr || size == 0) {
    PW_LOG_ERROR("DeviceLink: failed to serialize outbound packet");
    return false;
  }
  const pw::ConstByteSpan bytes(packet.get(), size);
  if (!tx_sender_(bytes)) {
    PW_LOG_ERROR("DeviceLink: TxByteSender failed to transmit %zu bytes",
                 bytes.size());
    return false;
  }
  return true;
}

bool DeviceLink::sendMessage(MessageHubId dest_hub_id,
                             uint16_t session_id,
                             const void* data,
                             size_t size,
                             uint32_t message_type,
                             uint32_t permissions) {
  if ((size > 0 && data == nullptr) || (size == 0 && data != nullptr)) {
    PW_LOG_ERROR("DeviceLink: sendMessage called with %s data and size=%zu",
                 data == nullptr ? "null" : "non-null",
                 size);
    return false;
  }
  if (!CheckTxSender()) {
    return false;
  }
  PW_LOG_DEBUG("DeviceLink: sendMessage hub=0x%016" PRIx64 " session=%" PRIu16
               " size=%zu",
               dest_hub_id,
               session_id,
               size);
  size_t packet_size = 0;
  // TODO: b/563112010 - Stamp the actual source hub ID once
  // MessageProxyTransport::sendMessage provides it.
  return Send(serializeDataMessage(allocator_,
                                   local_hub_id_,
                                   dest_hub_id,
                                   session_id,
                                   data,
                                   size,
                                   message_type,
                                   permissions,
                                   packet_size),
              packet_size);
}

void DeviceLink::onHubRegistered(const ::chre::message::MessageHubInfo& info) {
  PW_LOG_INFO("DeviceLink: onHubRegistered hub=0x%016" PRIx64 " name=\"%s\"",
              info.id,
              info.name == nullptr ? "" : info.name);
  if (!CheckTxSender()) {
    return;
  }
  size_t packet_size = 0;
  Send(serializeRegisterHub(allocator_, info.id, info, packet_size),
       packet_size);
}

void DeviceLink::onHubUnregistered(MessageHubId hub_id) {
  PW_LOG_INFO("DeviceLink: onHubUnregistered hub=0x%016" PRIx64, hub_id);
  if (!CheckTxSender()) {
    return;
  }
  size_t packet_size = 0;
  Send(serializeUnregisterHub(allocator_, hub_id, hub_id, packet_size),
       packet_size);
}

void DeviceLink::onEndpointRegistered(
    MessageHubId hub_id, const ::chre::message::EndpointInfo& info) {
  PW_LOG_INFO("DeviceLink: onEndpointRegistered hub=0x%016" PRIx64
              " endpoint=0x%016" PRIx64 " name=\"%s\"",
              hub_id,
              info.id,
              info.name);
  if (!CheckTxSender()) {
    return;
  }
  size_t packet_size = 0;
  Send(serializeRegisterEndpoint(
           allocator_, hub_id, kUnaddressed, info, packet_size),
       packet_size);
}

void DeviceLink::onEndpointUnregistered(MessageHubId hub_id,
                                        EndpointId endpoint_id) {
  PW_LOG_INFO("DeviceLink: onEndpointUnregistered hub=0x%016" PRIx64
              " endpoint=0x%016" PRIx64,
              hub_id,
              endpoint_id);
  if (!CheckTxSender()) {
    return;
  }
  size_t packet_size = 0;
  Send(serializeUnregisterEndpoint(
           allocator_, hub_id, kUnaddressed, endpoint_id, packet_size),
       packet_size);
}

void DeviceLink::onEndpointService(
    MessageHubId hub_id,
    EndpointId endpoint_id,
    const ::chre::message::ServiceInfo& service) {
  PW_LOG_INFO(
      "DeviceLink: onEndpointService hub=0x%016" PRIx64
      " endpoint=0x%016" PRIx64 " service=\"%s\"",
      hub_id,
      endpoint_id,
      service.serviceDescriptor == nullptr ? "" : service.serviceDescriptor);
  if (!CheckTxSender()) {
    return;
  }
  size_t packet_size = 0;
  Send(serializeEndpointService(
           allocator_, hub_id, kUnaddressed, endpoint_id, service, packet_size),
       packet_size);
}

void DeviceLink::onEndpointReady(MessageHubId hub_id, EndpointId endpoint_id) {
  PW_LOG_INFO("DeviceLink: onEndpointReady hub=0x%016" PRIx64
              " endpoint=0x%016" PRIx64,
              hub_id,
              endpoint_id);
  if (!CheckTxSender()) {
    return;
  }
  size_t packet_size = 0;
  Send(serializeEndpointReady(
           allocator_, hub_id, kUnaddressed, endpoint_id, packet_size),
       packet_size);
}

void DeviceLink::onSessionOpenRequest(MessageHubId dest_hub_id,
                                      const ::chre::message::Session& session) {
  PW_LOG_INFO("DeviceLink: onSessionOpenRequest hub=0x%016" PRIx64
              " session=%" PRIu16,
              dest_hub_id,
              session.sessionId);
  if (!CheckTxSender()) {
    return;
  }
  size_t packet_size = 0;
  Send(serializeSessionOpenRequest(allocator_,
                                   session.initiator.messageHubId,
                                   dest_hub_id,
                                   session,
                                   packet_size),
       packet_size);
}

void DeviceLink::onSessionOpened(MessageHubId dest_hub_id,
                                 ::chre::message::SessionId session_id) {
  PW_LOG_INFO("DeviceLink: onSessionOpened hub=0x%016" PRIx64
              " session=%" PRIu16,
              dest_hub_id,
              session_id);
  if (!CheckTxSender()) {
    return;
  }
  size_t packet_size = 0;
  // TODO: b/563112010 - Stamp the actual source hub ID once
  // MessageProxyTransport::onSessionOpened provides it.
  Send(serializeSessionOpened(
           allocator_, local_hub_id_, dest_hub_id, session_id, packet_size),
       packet_size);
}

void DeviceLink::onSessionClosed(MessageHubId dest_hub_id,
                                 ::chre::message::SessionId session_id,
                                 ::chre::message::Reason reason) {
  PW_LOG_INFO("DeviceLink: onSessionClosed hub=0x%016" PRIx64
              " session=%" PRIu16 " reason=%" PRIu8,
              dest_hub_id,
              session_id,
              static_cast<uint8_t>(reason));
  if (!CheckTxSender()) {
    return;
  }
  size_t packet_size = 0;
  // TODO: b/563112010 - Stamp the actual source hub ID once
  // MessageProxyTransport::onSessionClosed provides it.
  Send(serializeSessionClosed(allocator_,
                              local_hub_id_,
                              dest_hub_id,
                              session_id,
                              reason,
                              packet_size),
       packet_size);
}

#ifdef CHRE_DATA_FLOW_SUPPORT_ENABLED
// TODO: b/588073154 - Implement DataFlow transport callbacks.
void DeviceLink::onRegisterDataFlowSink(
    MessageHubId /* hub_id */,
    ::chre::message::DataFlowSinkRegistration&& /* registration */) {}

void DeviceLink::onDataFlowSinkUnregistered(
    MessageHubId /* hub_id */,
    const ::chre::message::DataFlowSinkUnregistration& /* unregistration */) {}

void DeviceLink::onDataFlowStopped(
    MessageHubId /* hub_id */,
    const ::chre::message::DataFlowStopped& /* stopped */) {}

void DeviceLink::onDataFlowAlert(
    MessageHubId /* hub_id */,
    const ::chre::message::DataFlowAlert& /* alert */) {}
#endif  // CHRE_DATA_FLOW_SUPPORT_ENABLED

}  // namespace pw::chre
