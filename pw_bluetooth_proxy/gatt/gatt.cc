// Copyright 2025 The Pigweed Authors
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

#include "pw_bluetooth_proxy/gatt/gatt.h"

#include <mutex>

#include "lib/stdcompat/utility.h"
#include "pw_assert/check.h"
#include "pw_bluetooth/att.emb.h"
#include "pw_bluetooth/emboss_util.h"
#include "pw_bluetooth/l2cap_frames.emb.h"
#include "pw_containers/algorithm.h"
#include "pw_log/log.h"
#include "pw_span/cast.h"
#include "pw_status/try.h"

namespace pw::bluetooth::proxy::gatt {

void Client::Delegate::HandleNotification(ConnectionHandle connection_handle,
                                          AttributeHandle value_handle,
                                          multibuf::MultiBuf&& value) {
  DoHandleNotification(connection_handle, value_handle, std::move(value));
}

void Client::Delegate::HandleError(Error error,
                                   ConnectionHandle connection_handle) {
  DoHandleError(error, connection_handle);
}

Client::Client()
    : client_id_(internal::ClientId{0}),
      connection_handle_(ConnectionHandle{0}),
      gatt_(nullptr) {}

Client::~Client() { Close(); }

Client::Client(Client&& other) { Move(std::move(other)); }

Client& Client::operator=(Client&& other) {
  Move(std::move(other));
  return *this;
}

void Client::Move(Client&& other) {
  if (gatt_ != nullptr) {
    Close();
  }
  client_id_ = other.client_id_;
  connection_handle_ = other.connection_handle_;
  gatt_ = std::exchange(other.gatt_, nullptr);
}

Client::Client(internal::ClientId client_id,
               ConnectionHandle connection_handle,
               Gatt& gatt)
    : client_id_(client_id),
      connection_handle_(connection_handle),
      gatt_(&gatt) {}

void Client::Close() {
  if (gatt_ == nullptr) {
    // Already closed
    return;
  }
  gatt_->UnregisterClient(client_id_, connection_handle_);
  gatt_ = nullptr;
}

Status Client::InterceptNotification(AttributeHandle value_handle) {
  return gatt_->InterceptNotification(
      client_id_, connection_handle_, value_handle);
}

Status Client::CancelInterceptNotification(AttributeHandle value_handle) {
  return gatt_->CancelInterceptNotification(
      client_id_, connection_handle_, value_handle);
}

void Server::Delegate::HandleWriteWithoutResponse(
    ConnectionHandle connection_handle,
    AttributeHandle value_handle,
    multibuf::MultiBuf&& value) {
  DoHandleWriteWithoutResponse(
      connection_handle, value_handle, std::move(value));
}

void Server::Delegate::HandleWriteAvailable(
    ConnectionHandle connection_handle) {
  DoHandleWriteAvailable(connection_handle);
}

void Server::Delegate::HandleError(Error error,
                                   ConnectionHandle connection_handle) {
  DoHandleError(error, connection_handle);
}

Server::Server(internal::ServerId server_id,
               ConnectionHandle connection_handle,
               Gatt& gatt)
    : server_id_(server_id),
      connection_handle_(connection_handle),
      gatt_(&gatt) {}

Server::~Server() { Close(); }

Server::Server(Server&& other) { Move(std::move(other)); }

Server& Server::operator=(Server&& other) {
  Move(std::move(other));
  return *this;
}

void Server::Move(Server&& other) {
  if (gatt_ != nullptr) {
    Close();
  }
  server_id_ = other.server_id_;
  connection_handle_ = other.connection_handle_;
  gatt_ = std::exchange(other.gatt_, nullptr);
}

void Server::Close() {
  if (gatt_ == nullptr) {
    // Already closed
    return;
  }
  gatt_->UnregisterServer(server_id_, connection_handle_);
  gatt_ = nullptr;
}

Status Server::AddCharacteristic(CharacteristicInfo characteristic) {
  if (gatt_ == nullptr) {
    return Status::FailedPrecondition();
    ;
  }
  return gatt_->AddCharacteristic(
      server_id_, connection_handle_, characteristic);
}

Status Server::RemoveCharacteristic(CharacteristicInfo characteristic) {
  if (gatt_ == nullptr) {
    return Status::FailedPrecondition();
  }
  return gatt_->RemoveCharacteristic(
      server_id_, connection_handle_, characteristic);
}

StatusWithMultiBuf Server::SendNotification(AttributeHandle value_handle,
                                            multibuf::MultiBuf&& value) {
  if (gatt_ == nullptr) {
    return {.status = Status::FailedPrecondition(), .buf = std::move(value)};
  }
  return gatt_->SendNotification(
      server_id_, connection_handle_, value_handle, std::move(value));
}

Gatt::Gatt(L2capChannelManagerInterface& l2cap,
           Allocator& allocator,
           multibuf::MultiBufAllocator& multibuf_allocator)
    : l2cap_(l2cap),
      allocator_(allocator),
      multibuf_allocator_(multibuf_allocator),
      connections_(allocator) {}

Gatt::~Gatt() { ResetConnections(); }

Result<Client> Gatt::CreateClient(ConnectionHandle connection_handle,
                                  Client::Delegate& delegate) {
  PW_TRY(EnsureAttChannelIntercepted(connection_handle));

  std::lock_guard lock(mutex_);
  if (next_id_ == std::numeric_limits<uint16_t>::max()) {
    return Status::ResourceExhausted();
  }

  auto conn_iter = connections_.find(cpp23::to_underlying(connection_handle));
  if (conn_iter == connections_.end() ||
      conn_iter->second.att_channel == nullptr) {
    PW_LOG_WARN(
        "Connection %#x unavailable after ATT channel interception in "
        "CreateClient",
        unsigned{cpp23::to_underlying(connection_handle)});
    return Status::Unavailable();
  }

  internal::ClientId client_id{next_id_++};

  auto result = conn_iter->second.clients.try_emplace(
      cpp23::to_underlying(client_id), &delegate);
  if (!result.has_value()) {
    return Status::Unavailable();
  }
  PW_CHECK(result->second);

  return Client(client_id, connection_handle, *this);
}

Result<Server> Gatt::CreateServer(
    ConnectionHandle connection_handle,
    span<const CharacteristicInfo> characteristics,
    Server::Delegate& delegate) {
  PW_TRY(EnsureAttChannelIntercepted(connection_handle));

  std::lock_guard lock(mutex_);
  auto conn_iter = connections_.find(cpp23::to_underlying(connection_handle));
  if (conn_iter == connections_.end() ||
      conn_iter->second.att_channel == nullptr) {
    PW_LOG_WARN(
        "Connection %#x unavailable after ATT channel interception in "
        "CreateServer",
        unsigned{cpp23::to_underlying(connection_handle)});
    return Status::Unavailable();
  }

  // Ensure that no characteristics are already registered.
  for (auto characteristic : characteristics) {
    if (conn_iter->second.characteristics.find(
            cpp23::to_underlying(characteristic.value_handle)) !=
        conn_iter->second.characteristics.end()) {
      return Status::AlreadyExists();
    }
  }

  if (next_id_ == std::numeric_limits<uint16_t>::max()) {
    return Status::ResourceExhausted();
  }

  internal::ServerId server_id{next_id_++};
  auto server_result = conn_iter->second.servers.try_emplace(
      cpp23::to_underlying(server_id), &delegate);
  if (!server_result.has_value()) {
    return Status::ResourceExhausted();
  }
  PW_CHECK(server_result->second);

  CharacteristicMap characteristics_temp(allocator_);
  for (const auto& characteristic : characteristics) {
    auto result = characteristics_temp.try_emplace(
        cpp23::to_underlying(characteristic.value_handle), server_id);
    if (!result.has_value()) {
      conn_iter->second.servers.erase(cpp23::to_underlying(server_id));
      return Status::ResourceExhausted();
    }
    PW_CHECK(result->second);
  }
  conn_iter->second.characteristics.merge(characteristics_temp);

  return Server(server_id, connection_handle, *this);
}

void Gatt::UnregisterClient(internal::ClientId client_id,
                            ConnectionHandle connection_handle) {
  Client::Delegate* delegate = nullptr;
  {
    std::lock_guard queue_lock(delegate_mutex_);
    std::lock_guard lock(mutex_);
    auto conn_iter = connections_.find(cpp23::to_underlying(connection_handle));
    if (conn_iter == connections_.end()) {
      return;
    }
    auto client_iter =
        conn_iter->second.clients.find(cpp23::to_underlying(client_id));
    if (client_iter == conn_iter->second.clients.end()) {
      return;
    }
    for (auto iter = conn_iter->second.intercepted_notifications_.begin();
         iter != conn_iter->second.intercepted_notifications_.end();) {
      if (iter->second == client_id) {
        iter = conn_iter->second.intercepted_notifications_.erase(iter);
        continue;
      }
      ++iter;
    }
    delegate = client_iter->second;
    conn_iter->second.clients.erase(client_iter);

    // Clean up pending_notifications_.
    for (auto iter = pending_notifications_.begin();
         iter != pending_notifications_.end();) {
      if (iter->client_id == client_id) {
        iter = pending_notifications_.erase(iter);
        continue;
      }
      ++iter;
    }
  }

  // Call outside of lock to avoid deadlock.
  delegate->HandleError(Error::kClosedByClient, connection_handle);

  // Leave connection/channel in connections_ map even if there are no clients
  // remaining.
}

void Gatt::UnregisterServer(internal::ServerId server_id,
                            ConnectionHandle connection_handle) {
  Server::Delegate* delegate = nullptr;
  {
    std::lock_guard queue_lock(delegate_mutex_);
    std::lock_guard lock(mutex_);
    auto conn_iter = connections_.find(cpp23::to_underlying(connection_handle));
    if (conn_iter == connections_.end()) {
      return;
    }

    auto server_iter =
        conn_iter->second.servers.find(cpp23::to_underlying(server_id));
    if (server_iter == conn_iter->second.servers.end()) {
      return;
    }

    // Erase all characteristics owned by the server.
    for (auto iter = conn_iter->second.characteristics.begin();
         iter != conn_iter->second.characteristics.end();) {
      if (iter->second != server_id) {
        ++iter;
        continue;
      }
      iter = conn_iter->second.characteristics.erase(iter);
    }

    delegate = server_iter->second;
    conn_iter->second.servers.erase(server_iter);

    // Clean up write_available_queue_ and pending_write_commands_.
    for (auto iter = write_available_queue_.begin();
         iter != write_available_queue_.end();) {
      if (iter->server_id == server_id) {
        iter = write_available_queue_.erase(iter);
        continue;
      }
      ++iter;
    }
    for (auto iter = pending_write_commands_.begin();
         iter != pending_write_commands_.end();) {
      if (iter->server_id == server_id) {
        iter = pending_write_commands_.erase(iter);
        continue;
      }
      ++iter;
    }
  }

  // Call outside of lock to avoid deadlock.
  delegate->HandleError(Error::kClosedByClient, connection_handle);

  // Leave connection/channel in connections_ map even if there are no servers
  // remaining.
}

Status Gatt::InterceptNotification(internal::ClientId client,
                                   ConnectionHandle connection_handle,
                                   AttributeHandle value_handle) {
  std::lock_guard lock(mutex_);

  auto conn_iter = connections_.find(cpp23::to_underlying(connection_handle));
  if (conn_iter == connections_.end() ||
      conn_iter->second.att_channel == nullptr ||
      !conn_iter->second.clients.contains(cpp23::to_underlying(client))) {
    return Status::NotFound();
  }

  auto notification_iter =
      pw::containers::Find(conn_iter->second.intercepted_notifications_,
                           std::make_pair(value_handle, client));
  if (notification_iter != conn_iter->second.intercepted_notifications_.end()) {
    return Status::AlreadyExists();
  }

  bool success = conn_iter->second.intercepted_notifications_.try_emplace_back(
      value_handle, client);

  if (!success) {
    return Status::Unavailable();
  }

  return OkStatus();
}

Status Gatt::CancelInterceptNotification(internal::ClientId client,
                                         ConnectionHandle connection_handle,
                                         AttributeHandle value_handle) {
  std::lock_guard lock(mutex_);
  auto conn_iter = connections_.find(cpp23::to_underlying(connection_handle));
  if (conn_iter == connections_.end() ||
      conn_iter->second.att_channel == nullptr ||
      !conn_iter->second.clients.contains(cpp23::to_underlying(client))) {
    return Status::NotFound();
  }

  auto notification_iter =
      pw::containers::Find(conn_iter->second.intercepted_notifications_,
                           std::make_pair(value_handle, client));
  if (notification_iter == conn_iter->second.intercepted_notifications_.end()) {
    return Status::NotFound();
  }

  conn_iter->second.intercepted_notifications_.erase(notification_iter);
  return OkStatus();
}

Result<UniquePtr<ChannelProxy>> Gatt::InterceptAttChannel(
    ConnectionHandle connection_handle) {
  return l2cap_.InterceptBasicModeChannel(
      {.connection_handle = connection_handle,
       .local_channel_id = static_cast<uint16_t>(
           emboss::L2capFixedCid::LE_U_ATTRIBUTE_PROTOCOL),
       .remote_channel_id = static_cast<uint16_t>(
           emboss::L2capFixedCid::LE_U_ATTRIBUTE_PROTOCOL),
       .transport = AclTransportType::kLe,
       .allow_data_loss = false},
      pw::bind_member<&Gatt::OnSpanReceivedFromController>(this),
      pw::bind_member<&Gatt::OnSpanReceivedFromHost>(this),
      [this, connection_handle](L2capChannelEvent event) {
        OnL2capEvent(event, connection_handle);
      });
}

bool Gatt::OnSpanReceivedFromController(ConstByteSpan payload,
                                        ConnectionHandle connection_handle,
                                        uint16_t /*local_channel_id*/,
                                        uint16_t /*remote_channel_id*/) {
  std::lock_guard queue_lock(delegate_mutex_);
  bool intercepted = false;
  {
    std::lock_guard lock(mutex_);
    auto conn_iter = connections_.find(cpp23::to_underlying(connection_handle));
    if (conn_iter == connections_.end()) {
      return false;
    }

    if (payload.size() < sizeof(emboss::AttOpcode)) {
      return false;
    }

    const emboss::AttOpcode op_code{static_cast<uint8_t>(payload[0])};

    PW_MODIFY_DIAGNOSTICS_PUSH();
    PW_MODIFY_DIAGNOSTIC(ignored, "-Wswitch-enum");
    switch (op_code) {
      case emboss::AttOpcode::ATT_WRITE_CMD:
        intercepted = OnAttWriteCmdFromController(payload, conn_iter);
        break;
      case emboss::AttOpcode::ATT_HANDLE_VALUE_NTF:
        intercepted = OnAttHandleValueNtfFromController(payload, conn_iter);
        break;
      default:
        break;
    }
    PW_MODIFY_DIAGNOSTICS_POP();
  }

  // Invoke client and server delegates outside of mutex_ to avoid deadlock if
  // the delegate calls back into Client/Gatt/Server APIs.
  for (auto iter = pending_notifications_.begin();
       iter != pending_notifications_.end();) {
    if (iter->connection_handle == connection_handle) {
      iter->delegate->HandleNotification(
          connection_handle, iter->att_handle, std::move(iter->value));
      iter = pending_notifications_.erase(iter);
      continue;
    }
    ++iter;
  }

  for (auto iter = pending_write_commands_.begin();
       iter != pending_write_commands_.end();) {
    if (iter->connection_handle == connection_handle) {
      iter->delegate->HandleWriteWithoutResponse(
          connection_handle, iter->att_handle, std::move(iter->value));
      iter = pending_write_commands_.erase(iter);
      continue;
    }
    ++iter;
  }

  return intercepted;
}

bool Gatt::OnSpanReceivedFromHost(ConstByteSpan /*payload*/,
                                  ConnectionHandle /*connection_handle*/,
                                  uint16_t /*local_channel_id*/,
                                  uint16_t /*remote_channel_id*/) {
  // Intercepting outbound ATT packets is not supported.
  return false;
}

void Gatt::OnL2capEvent(L2capChannelEvent event,
                        ConnectionHandle connection_handle) {
  if (event == L2capChannelEvent::kReset) {
    ResetConnections();
  } else if (event == L2capChannelEvent::kChannelClosedByOther) {
    OnChannelClosedEvent(connection_handle);
  } else if (event == L2capChannelEvent::kWriteAvailable) {
    OnWriteAvailable(connection_handle);
  }
}

void Gatt::OnChannelClosedEvent(ConnectionHandle connection_handle) {
  ClientMap closing_clients(allocator_);
  ServerMap closing_servers(allocator_);
  // Destroyed after the locks are released, since destroying it waits for
  // channel callbacks that acquire them.
  UniquePtr<ChannelProxy> closing_channel;

  {
    std::lock_guard queue_lock(delegate_mutex_);
    std::lock_guard lock(mutex_);

    auto conn_iter = connections_.find(cpp23::to_underlying(connection_handle));
    if (conn_iter == connections_.end()) {
      return;
    }

    Connection& conn = conn_iter->second;
    closing_clients.swap(conn.clients);
    closing_servers.swap(conn.servers);
    closing_channel = std::move(conn.att_channel);

    connections_.erase(conn_iter);

    // Clean up write_available_queue_, pending_notifications_, and
    // pending_write_commands_.
    for (auto iter = write_available_queue_.begin();
         iter != write_available_queue_.end();) {
      if (iter->connection_handle == connection_handle) {
        iter = write_available_queue_.erase(iter);
        continue;
      }
      ++iter;
    }
    for (auto iter = pending_notifications_.begin();
         iter != pending_notifications_.end();) {
      if (iter->connection_handle == connection_handle) {
        iter = pending_notifications_.erase(iter);
        continue;
      }
      ++iter;
    }
    for (auto iter = pending_write_commands_.begin();
         iter != pending_write_commands_.end();) {
      if (iter->connection_handle == connection_handle) {
        iter = pending_write_commands_.erase(iter);
        continue;
      }
      ++iter;
    }
  }

  // Notify delegates outside of mutex to avoid deadlock.
  for (auto& [client_id, delegate] : closing_clients) {
    delegate->HandleError(Error::kDisconnection, connection_handle);
  }

  // Notify delegates outside of mutex to avoid deadlock.
  for (auto& [server_id, delegate] : closing_servers) {
    delegate->HandleError(Error::kDisconnection, connection_handle);
  }
}

void Gatt::OnWriteAvailable(ConnectionHandle connection_handle) {
  std::lock_guard queue_lock(delegate_mutex_);
  {
    std::lock_guard lock(mutex_);

    auto conn_iter = connections_.find(cpp23::to_underlying(connection_handle));
    if (conn_iter == connections_.end()) {
      return;
    }

    for (auto& [server_id, delegate] : conn_iter->second.servers) {
      bool inserted =
          write_available_queue_.try_emplace_back(QueuedWriteAvailable{
              internal::ServerId{server_id}, delegate, connection_handle});
      if (!inserted) {
        PW_LOG_WARN(
            "Cannot allocate write_available_queue_ item, unable to notify "
            "more servers");
        break;
      }
    }
  }

  // Call delegate outside of mutex_ lock to avoid deadlock if the delegate
  // calls back into Server/Gatt APIs.
  for (auto iter = write_available_queue_.begin();
       iter != write_available_queue_.end();) {
    if (iter->connection_handle == connection_handle) {
      iter->delegate->HandleWriteAvailable(connection_handle);
      iter = write_available_queue_.erase(iter);
      continue;
    }
    ++iter;
  }
}

void Gatt::ResetConnections() {
  ConnectionMap closed_connections(allocator_);

  {
    std::lock_guard queue_lock(delegate_mutex_);
    std::lock_guard lock(mutex_);
    closed_connections.swap(connections_);
    write_available_queue_.clear();
    pending_notifications_.clear();
    pending_write_commands_.clear();
  }

  // Notify delegates outside of mutex to avoid deadlock.
  for (auto& [handle, conn] : closed_connections) {
    for (auto& [client_id, delegate] : conn.clients) {
      delegate->HandleError(Error::kReset, ConnectionHandle{handle});
    }
    for (auto& [server_id, delegate] : conn.servers) {
      delegate->HandleError(Error::kReset, ConnectionHandle{handle});
    }
  }
}

StatusWithMultiBuf Gatt::SendNotification(internal::ServerId server_id,
                                          ConnectionHandle connection_handle,
                                          AttributeHandle value_handle,
                                          multibuf::MultiBuf&& value) {
  std::lock_guard lock(mutex_);

  auto conn_iter = connections_.find(cpp23::to_underlying(connection_handle));
  if (conn_iter == connections_.end()) {
    PW_LOG_WARN(
        "Attempt to send GATT notification for non-offloaded connection");
    return {Status::FailedPrecondition(), std::move(value)};
  }

  auto char_iter = conn_iter->second.characteristics.find(
      cpp23::to_underlying(value_handle));
  if (char_iter == conn_iter->second.characteristics.end()) {
    PW_LOG_WARN(
        "Attempt to send GATT notification for non-offloaded attribute");
    return {Status::FailedPrecondition(), std::move(value)};
  }

  if (char_iter->second != server_id) {
    PW_LOG_WARN(
        "Attempt to send GATT notification for attribute owned by different "
        "server");
    return {Status::InvalidArgument(), std::move(value)};
  }

  const size_t packet_size =
      emboss::AttHandleValueNtf::MinSizeInBytes() + value.size();
  std::optional<multibuf::MultiBuf> multibuf_result =
      multibuf_allocator_.AllocateContiguous(packet_size);
  if (!multibuf_result.has_value()) {
    PW_LOG_WARN("Failed to allocate buffer for TX GATT notification");
    return {Status::ResourceExhausted(), std::move(value)};
  }
  multibuf::MultiBuf multibuf = std::move(*multibuf_result);
  span<uint8_t> multibuf_span =
      span_cast<uint8_t>(multibuf.ContiguousSpan().value());

  Result<emboss::AttHandleValueNtfWriter> writer =
      MakeEmbossWriter<emboss::AttHandleValueNtfWriter>(
          static_cast<int32_t>(value.size()), &multibuf_span);
  PW_CHECK(writer.ok());
  writer->attribute_opcode().Write(emboss::AttOpcode::ATT_HANDLE_VALUE_NTF);
  writer->attribute_handle().Write(cpp23::to_underlying(value_handle));

  span<uint8_t> attribute_bytes(
      writer->attribute_value().BackingStorage().data(),
      writer->attribute_value().SizeInBytes());
  PW_CHECK_OK(value.CopyTo(as_writable_bytes(attribute_bytes)));

  StatusWithMultiBuf write_result =
      conn_iter->second.att_channel->Write(std::move(multibuf));
  if (!write_result.status.ok()) {
    return {write_result.status, std::move(value)};
  }
  return {OkStatus()};
}

Status Gatt::EnsureAttChannelIntercepted(ConnectionHandle connection_handle) {
  uint32_t intercept_token = 0;
  {
    std::lock_guard lock(mutex_);
    if (next_id_ == std::numeric_limits<uint16_t>::max()) {
      return Status::ResourceExhausted();
    }
    intercept_token = next_intercept_token_ + 1;
    auto result = connections_.try_emplace(
        cpp23::to_underlying(connection_handle), allocator_, intercept_token);
    if (!result.has_value()) {
      return Status::Unavailable();
    }
    auto [conn_iter, inserted] = result.value();
    if (!inserted) {
      // Another thread is currently intercepting this connection's ATT channel.
      if (conn_iter->second.att_channel == nullptr) {
        PW_LOG_WARN(
            "ATT channel interception already in progress for connection %#x",
            unsigned{cpp23::to_underlying(connection_handle)});
        return Status::Unavailable();
      }
      return OkStatus();
    }
    next_intercept_token_ = intercept_token;
  }

  // Call into L2capChannelManagerInterface with no locks held to avoid AB-BA
  // deadlocks with the async ProxyHost dispatcher thread and lock-order
  // inversions if InterceptBasicModeChannel() delivers L2capChannelEvents
  // synchronously.
  Result<UniquePtr<ChannelProxy>> channel_result =
      InterceptAttChannel(connection_handle);

  // Destroy any discarded ChannelProxy with no locks held, since destroying it
  // waits for channel callbacks that acquire delegate_mutex_ and mutex_.
  UniquePtr<ChannelProxy> discarded_channel;
  {
    std::lock_guard lock(mutex_);
    auto conn_iter = connections_.find(cpp23::to_underlying(connection_handle));
    if (!channel_result.ok()) {
      if (conn_iter != connections_.end() &&
          conn_iter->second.att_channel == nullptr &&
          conn_iter->second.intercept_token == intercept_token) {
        connections_.erase(conn_iter);
      }
      return Status::Unavailable();
    }
    if (conn_iter == connections_.end() ||
        conn_iter->second.att_channel != nullptr ||
        conn_iter->second.intercept_token != intercept_token) {
      // The connection was closed, reset, or re-intercepted while mutex_ was
      // released.
      PW_LOG_WARN(
          "Connection %#x state changed during ATT channel interception",
          unsigned{cpp23::to_underlying(connection_handle)});
      discarded_channel = std::move(channel_result.value());
      return Status::Unavailable();
    }
    conn_iter->second.att_channel = std::move(channel_result.value());
  }
  return OkStatus();
}

bool Gatt::OnAttHandleValueNtfFromController(
    ConstByteSpan payload, ConnectionMap::iterator conn_iter) {
  const size_t attribute_size =
      payload.size() - emboss::AttHandleValueNtf::MinSizeInBytes();

  Result<emboss::AttHandleValueNtfView> view =
      MakeEmbossView<emboss::AttHandleValueNtfView>(
          static_cast<int32_t>(attribute_size),
          reinterpret_cast<const uint8_t*>(payload.data()),
          payload.size());
  if (!view.ok()) {
    PW_LOG_WARN("Received invalid ATT_HANDLE_VALUE_NTF");
    return false;
  }

  PW_CHECK(view->attribute_opcode().Read() ==
           emboss::AttOpcode::ATT_HANDLE_VALUE_NTF);

  AttributeHandle att_handle{view->attribute_handle().Read()};

  bool intercepted = false;
  for (auto& [intercepted_handle, client_id] :
       conn_iter->second.intercepted_notifications_) {
    if (att_handle != intercepted_handle) {
      continue;
    }
    intercepted = true;

    auto client_iter =
        conn_iter->second.clients.find(cpp23::to_underlying(client_id));
    PW_CHECK(client_iter != conn_iter->second.clients.end());

    std::optional<multibuf::MultiBuf> buffer =
        multibuf_allocator_.AllocateContiguous(attribute_size);
    if (!buffer.has_value()) {
      PW_LOG_WARN("Failed to allocate multibuf for attribute value");
      continue;
    }

    pw::span<const uint8_t> backing_storage(
        view->attribute_value().BackingStorage().data(),
        view->attribute_value().SizeInBytes());
    auto bytes_copied = buffer->CopyFrom(as_bytes(backing_storage));
    PW_CHECK(bytes_copied.ok());
    PW_CHECK_UINT_EQ(bytes_copied.size(), attribute_size);

    // Queue the notification; the delegate is invoked outside of mutex_ to
    // avoid deadlock if it calls back into Client/Gatt APIs.
    if (!pending_notifications_.try_emplace_back(
            PendingNotification{client_id,
                                client_iter->second,
                                ConnectionHandle{conn_iter->first},
                                att_handle,
                                std::move(*buffer)})) {
      PW_LOG_WARN("Failed to queue pending notification");
      continue;
    }
  }

  return intercepted;
}

bool Gatt::OnAttWriteCmdFromController(ConstByteSpan payload,
                                       ConnectionMap::iterator conn_iter) {
  if (payload.size() < emboss::AttWriteCmd::MinSizeInBytes()) {
    PW_LOG_WARN("Received invalid ATT_WRITE_CMD");
    return false;
  }
  const size_t attribute_size =
      payload.size() - emboss::AttWriteCmd::MinSizeInBytes();

  Result<emboss::AttWriteCmdView> view =
      MakeEmbossView<emboss::AttWriteCmdView>(
          static_cast<int32_t>(attribute_size),
          reinterpret_cast<const uint8_t*>(payload.data()),
          payload.size());
  if (!view.ok()) {
    PW_LOG_WARN("Received invalid ATT_WRITE_CMD");
    return false;
  }

  PW_CHECK(view->attribute_opcode().Read() == emboss::AttOpcode::ATT_WRITE_CMD);

  AttributeHandle att_handle{view->attribute_handle().Read()};

  auto char_iter =
      conn_iter->second.characteristics.find(cpp23::to_underlying(att_handle));
  if (char_iter == conn_iter->second.characteristics.end()) {
    return false;
  }

  auto server_iter =
      conn_iter->second.servers.find(cpp23::to_underlying(char_iter->second));
  PW_CHECK(server_iter != conn_iter->second.servers.end());

  std::optional<multibuf::MultiBuf> buffer =
      multibuf_allocator_.AllocateContiguous(attribute_size);
  if (!buffer.has_value()) {
    PW_LOG_WARN("Failed to allocate multibuf for attribute value");
    return true;
  }

  pw::span<const uint8_t> backing_storage(
      view->attribute_value().BackingStorage().data(),
      view->attribute_value().SizeInBytes());
  auto bytes_copied = buffer->CopyFrom(as_bytes(backing_storage));
  PW_CHECK(bytes_copied.ok());
  PW_CHECK_UINT_EQ(bytes_copied.size(), attribute_size);

  // Queue the write command; the delegate is invoked outside of mutex_ to
  // avoid deadlock if it calls back into Server/Gatt APIs.
  if (!pending_write_commands_.try_emplace_back(
          PendingWriteCommand{char_iter->second,
                              server_iter->second,
                              ConnectionHandle{conn_iter->first},
                              att_handle,
                              std::move(*buffer)})) {
    PW_LOG_WARN("Failed to queue pending write command");
    return true;
  }

  // The command was intercepted.
  return true;
}

Status Gatt::AddCharacteristic(internal::ServerId server_id,
                               ConnectionHandle connection_handle,
                               CharacteristicInfo characteristic) {
  std::lock_guard lock(mutex_);
  auto conn_iter = connections_.find(cpp23::to_underlying(connection_handle));
  if (conn_iter == connections_.end()) {
    return Status::FailedPrecondition();
  }

  auto server_iter =
      conn_iter->second.servers.find(cpp23::to_underlying(server_id));
  if (server_iter == conn_iter->second.servers.end()) {
    return Status::FailedPrecondition();
  }

  auto result = conn_iter->second.characteristics.try_emplace(
      cpp23::to_underlying(characteristic.value_handle), server_id);
  if (!result.has_value()) {
    return Status::ResourceExhausted();
  }
  if (!result->second) {
    return Status::AlreadyExists();
  }

  return OkStatus();
}

Status Gatt::RemoveCharacteristic(internal::ServerId server_id,
                                  ConnectionHandle connection_handle,
                                  CharacteristicInfo characteristic) {
  std::lock_guard lock(mutex_);
  auto conn_iter = connections_.find(cpp23::to_underlying(connection_handle));
  if (conn_iter == connections_.end()) {
    return Status::FailedPrecondition();
  }

  auto char_iter = conn_iter->second.characteristics.find(
      cpp23::to_underlying(characteristic.value_handle));
  if (char_iter == conn_iter->second.characteristics.end() ||
      char_iter->second != server_id) {
    return Status::NotFound();
  }

  conn_iter->second.characteristics.erase(char_iter);
  return OkStatus();
}

}  // namespace pw::bluetooth::proxy::gatt
