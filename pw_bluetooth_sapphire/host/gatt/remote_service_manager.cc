// Copyright 2023 The Pigweed Authors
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

#include "pw_bluetooth_sapphire/internal/host/gatt/remote_service_manager.h"

#include <pw_assert/check.h>
#include <pw_bytes/endian.h>

#include <algorithm>
#include <iterator>
#include <utility>

#include "pw_bluetooth_sapphire/internal/host/att/error.h"
#include "pw_bluetooth_sapphire/internal/host/common/log.h"
#include "pw_bluetooth_sapphire/internal/host/gatt/remote_service.h"

namespace bt::gatt::internal {

RemoteServiceManager::ServiceListRequest::ServiceListRequest(
    ServiceListCallback callback, const std::vector<UUID>& uuids)
    : callback_(std::move(callback)), uuids_(uuids) {
  PW_DCHECK(callback_);
}

void RemoteServiceManager::ServiceListRequest::Complete(
    att::Result<> status, const ServiceMap& services) {
  TRACE_DURATION("bluetooth",
                 "gatt::RemoteServiceManager::ServiceListRequest::Complete");

  ServiceList result;

  if (status.is_error() || services.empty()) {
    callback_(status, std::move(result));
    return;
  }

  for (const auto& iter : services) {
    auto& svc = iter.second;
    auto pred = [&svc](const UUID& uuid) { return svc->uuid() == uuid; };
    if (uuids_.empty() ||
        std::find_if(uuids_.begin(), uuids_.end(), pred) != uuids_.end()) {
      result.push_back(iter.second->GetWeakPtr());
    }
  }

  callback_(status, std::move(result));
}

RemoteServiceManager::RemoteServiceManager(std::unique_ptr<Client> client)
    : client_(std::move(client)), weak_self_(this) {
  PW_DCHECK(client_);

  client_->SetNotificationHandler(
      fit::bind_member<&RemoteServiceManager::OnNotification>(this));
}

RemoteServiceManager::~RemoteServiceManager() {
  client_->SetNotificationHandler({});
  // Invalidate weak pointers before clearing services so pending service
  // callbacks cannot invoke RemoteServiceManager handlers on a partially
  // destroyed object.
  weak_self_.InvalidatePtrs();
  services_.clear();

  // Resolve all pending requests with an error.
  att::Result<> status = ToResult(HostError::kFailed);

  auto pending = std::move(pending_list_services_requests_);
  while (!pending.empty()) {
    // This copies |services|.
    pending.front().Complete(status, services_);
    pending.pop();
  }
}

void RemoteServiceManager::Initialize(
    att::ResultFunction<> result_callback,
    fit::callback<void(uint16_t)> mtu_callback,
    std::vector<UUID> services_to_discover) {
  PW_CHECK(init_state_ == InitState::kUninitialized);
  init_state_ = InitState::kInitializingGattProfile;
  init_cb_ = std::move(result_callback);
  MergePendingDiscovery(services_to_discover);

  auto self = weak_self_.GetWeakPtr();

  client_->ExchangeMTU([self, mtu_cb = std::move(mtu_callback)](
                           att::Result<uint16_t> mtu_result) mutable {
    // The Client's Bearer may outlive this object.
    if (!self.is_alive()) {
      return;
    }

    // Support for the MTU exchange is optional, so if the peer indicated they
    // don't support it, we continue with initialization.
    if (mtu_result.is_ok() ||
        mtu_result.error_value().is(att::ErrorCode::kRequestNotSupported)) {
      bt_is_error(mtu_result, DEBUG, "gatt", "MTU exchange not supported");
      mtu_cb(mtu_result.value_or(att::kLEMinMTU));
      if (!self.is_alive()) {
        return;
      }
    } else {
      bt_log(INFO,
             "gatt",
             "MTU exchange failed: %s",
             bt_str(mtu_result.error_value()));
      self->CompleteInitialization(fit::error(mtu_result.error_value()));
      return;
    }

    self->InitializeGattProfileService([self](att::Result<> init_status) {
      if (!self.is_alive()) {
        return;
      }

      if (init_status == ToResult(HostError::kNotFound)) {
        // The GATT Profile service's Service Changed characteristic is
        // optional. Its absence implies that the set of GATT services on
        // the server is fixed, so the kNotFound error can be safely
        // ignored.
        bt_log(DEBUG,
               "gatt",
               "GATT Profile service not found. Assuming services are fixed.");
      } else if (init_status.is_error()) {
        self->CompleteInitialization(init_status);
        return;
      }

      self->init_state_ = InitState::kDiscoveringInitialServices;
      self->MaybeRunNextProcedure();
    });
  });
}

void RemoteServiceManager::DiscoverServices(std::vector<UUID> service_uuids) {
  if (init_state_ == InitState::kFailed) {
    return;
  }

  MergePendingDiscovery(service_uuids);

  if (init_state_ == InitState::kInitialized) {
    MaybeRunNextProcedure();
  }
}

void RemoteServiceManager::MergePendingDiscovery(
    const std::vector<UUID>& service_uuids) {
  if (discovered_all_services_) {
    return;
  }
  if (current_discovery_.has_value() && current_discovery_->uuids.empty()) {
    return;
  }
  if (pending_discovery_.has_value() && pending_discovery_->empty()) {
    return;
  }

  if (service_uuids.empty()) {
    // Empty vector represents discover-all.
    pending_discovery_.emplace();
    return;
  }

  for (const UUID& uuid : service_uuids) {
    if (discovered_service_uuids_.count(uuid) > 0) {
      continue;
    }
    if (current_discovery_.has_value() &&
        std::find(current_discovery_->uuids.begin(),
                  current_discovery_->uuids.end(),
                  uuid) != current_discovery_->uuids.end()) {
      continue;
    }
    if (!pending_discovery_.has_value()) {
      pending_discovery_.emplace();
    }
    if (std::find(pending_discovery_->begin(),
                  pending_discovery_->end(),
                  uuid) == pending_discovery_->end()) {
      pending_discovery_->push_back(uuid);
    }
  }
}

void RemoteServiceManager::CompleteInitialization(att::Result<> status) {
  TRACE_DURATION("bluetooth",
                 "gatt::RemoteServiceManager::CompleteInitialization");
  bt_log(DEBUG, "gatt", "RemoteServiceManager initialization complete");

  auto self = weak_self_.GetWeakPtr();
  auto init_cb = std::move(init_cb_);

  if (status.is_error()) {
    init_state_ = InitState::kFailed;
    pending_discovery_.reset();
    next_service_change_.reset();
    // Move services to a local before clearing so a removal handler destroying
    // |this| cannot trigger re-entrant services_.clear() in the destructor.
    ServiceMap services = std::move(services_);
    services.clear();
    if (!self.is_alive()) {
      return;
    }
    while (!pending_list_services_requests_.empty()) {
      ServiceListRequest request =
          std::move(pending_list_services_requests_.front());
      pending_list_services_requests_.pop();
      request.Complete(status, services_);
      if (!self.is_alive()) {
        return;
      }
    }
    if (init_cb) {
      init_cb(status);
    }
    return;
  }

  init_state_ = InitState::kInitialized;

  if (svc_watcher_) {
    // Notify all discovered services here.
    TRACE_DURATION("bluetooth", "gatt::RemoteServiceManager::svc_watcher_");
    ServiceList added;
    added.reserve(services_.size());
    std::transform(
        services_.begin(),
        services_.end(),
        std::back_inserter(added),
        [](ServiceMap::value_type& svc) { return svc.second->GetWeakPtr(); });
    notifying_service_watcher_ = true;
    svc_watcher_(/*removed=*/{}, std::move(added), /*modified=*/{});
    if (!self.is_alive()) {
      return;
    }
    notifying_service_watcher_ = false;
  }

  // Notify pending ListServices() requests.
  while (!pending_list_services_requests_.empty()) {
    ServiceListRequest request =
        std::move(pending_list_services_requests_.front());
    pending_list_services_requests_.pop();
    request.Complete(status, services_);
    if (!self.is_alive()) {
      return;
    }
  }

  if (init_cb) {
    init_cb(status);
    if (!self.is_alive()) {
      return;
    }
  }

  MaybeRunNextProcedure();
}

void RemoteServiceManager::MaybeRunNextProcedure() {
  if (init_state_ != InitState::kDiscoveringInitialServices &&
      init_state_ != InitState::kInitialized) {
    return;
  }

  if (current_discovery_.has_value() || current_service_change_.has_value() ||
      notifying_service_watcher_) {
    return;
  }

  if (init_state_ == InitState::kDiscoveringInitialServices) {
    // Drain all initial and queued discoveries before handling Service Changed
    // notifications as the last step of initialization. This reduces the
    // likelihood that returned services are instantly invalidated by Service
    // Changed notifications sent upon connection by bonded peers (Core Spec
    // v5.3, Vol 3, Part G, Sec 2.5.2).
    if (pending_discovery_.has_value()) {
      StartNextDiscovery();
      return;
    }
    if (next_service_change_.has_value()) {
      StartNextServiceChanged();
      return;
    }
    CompleteInitialization(fit::ok());
    return;
  }

  // Post-initialization: process Service Changed notifications before queued
  // incremental discoveries so incremental discovery sees an up-to-date table.
  if (next_service_change_.has_value()) {
    StartNextServiceChanged();
    return;
  }

  if (pending_discovery_.has_value()) {
    StartNextDiscovery();
    return;
  }
}

void RemoteServiceManager::StartNextDiscovery() {
  PW_CHECK(pending_discovery_.has_value());
  PW_CHECK(!current_discovery_.has_value());
  PW_CHECK(!current_service_change_.has_value());

  std::vector<UUID> uuids_to_discover = std::move(*pending_discovery_);
  pending_discovery_.reset();

  PW_DCHECK(services_.size() <= kMaxRemoteServices);
  current_discovery_ = DiscoveryState{
      uuids_to_discover,
      /*new_services=*/{},
      /*max_new_services=*/kMaxRemoteServices - services_.size(),
      /*exceeded_max_services=*/false,
  };

  auto self = weak_self_.GetWeakPtr();
  ServiceCallback svc_cb = [self](const ServiceData& service_data) {
    // The Client's Bearer may outlive this object.
    // Stop discovery, as there is nowhere to add the service.
    if (!self.is_alive()) {
      return att::Result<>(ToResult(HostError::kFailed));
    }
    PW_CHECK(self->current_discovery_.has_value());
    DiscoveryState& discovery = *self->current_discovery_;
    const att::Handle handle = service_data.range_start;

    // Skip services already tracked (e.g. GATT Profile service discovered
    // before general discovery, or services found in an earlier filtered pass).
    if (self->services_.find(handle) != self->services_.end()) {
      return att::Result<>(fit::ok());
    }

    if (discovery.new_services.find(handle) != discovery.new_services.end()) {
      bt_log(WARN,
             "gatt",
             "found duplicate service attribute handle! (%#.4x)",
             handle);
      return att::Result<>(fit::ok());
    }

    // Bound the memory a peer can make us allocate by declaring a large number
    // of services. Returning an error stops service discovery.
    if (discovery.new_services.size() >= discovery.max_new_services) {
      bt_log(WARN,
             "gatt",
             "peer has more than %zu services (at %#.4x); stopping discovery",
             kMaxRemoteServices,
             handle);
      discovery.exceeded_max_services = true;
      return att::Result<>(ToResult(HostError::kOutOfMemory));
    }

    discovery.new_services.emplace(handle, service_data);
    return att::Result<>(fit::ok());
  };

  att::ResultFunction<> status_cb = [self](att::Result<> status) {
    TRACE_DURATION("bluetooth",
                   "gatt::RemoteServiceManager::StartNextDiscovery::status_cb");

    // The Client's Bearer may outlive this object.
    if (!self.is_alive()) {
      return;
    }

    PW_CHECK(self->current_discovery_.has_value());
    DiscoveryState finished = std::move(*self->current_discovery_);
    self->current_discovery_.reset();

    if (finished.exceeded_max_services ||
        status == ToResult(HostError::kOutOfMemory)) {
      self->OnFatalError(att::Error(HostError::kOutOfMemory));
      return;
    }

    if (self->init_state_ == InitState::kDiscoveringInitialServices) {
      // Service discovery support is mandatory for servers (Core Spec v5.0,
      // Vol 3, Part G, Section 4.2).
      if (bt_is_error(status, TRACE, "gatt", "failed to discover services")) {
        self->CompleteInitialization(status);
        return;
      }

      self->CommitDiscoveryResults(finished, /*notify_watcher=*/false);
      self->MaybeRunNextProcedure();
      return;
    }

    PW_CHECK(self->init_state_ == InitState::kInitialized);

    if (bt_is_error(
            status, WARN, "gatt", "incremental service discovery failed")) {
      self->MaybeRunNextProcedure();
      return;
    }

    self->CommitDiscoveryResults(finished, /*notify_watcher=*/true);
    if (!self.is_alive()) {
      return;
    }

    self->MaybeRunNextProcedure();
  };

  DiscoverPrimaryAndSecondaryServicesInRange(std::move(uuids_to_discover),
                                             att::kHandleMin,
                                             att::kHandleMax,
                                             std::move(svc_cb),
                                             std::move(status_cb));
}

void RemoteServiceManager::CommitDiscoveryResults(
    const DiscoveryState& discovery, bool notify_watcher) {
  if (discovery.uuids.empty()) {
    discovered_all_services_ = true;
    discovered_service_uuids_.clear();
  } else if (!discovered_all_services_) {
    for (const UUID& uuid : discovery.uuids) {
      discovered_service_uuids_.insert(uuid);
    }
  }

  ServiceList added;
  added.reserve(discovery.new_services.size());
  for (const auto& [handle, service_data] : discovery.new_services) {
    PW_DCHECK(services_.size() < kMaxRemoteServices);
    auto svc =
        std::make_unique<RemoteService>(service_data, client_->GetWeakPtr());
    added.push_back(svc->GetWeakPtr());
    auto [_, inserted] = services_.try_emplace(handle, std::move(svc));
    PW_CHECK(inserted, "service with handle (%#.4x) already exists", handle);
  }

  if (notify_watcher && !added.empty() && svc_watcher_) {
    TRACE_DURATION("bluetooth", "gatt::RemoteServiceManager::svc_watcher_");
    auto self = weak_self_.GetWeakPtr();
    notifying_service_watcher_ = true;
    svc_watcher_(/*removed=*/{}, std::move(added), /*modified=*/{});
    if (!self.is_alive()) {
      return;
    }
    notifying_service_watcher_ = false;
  }
}

RemoteService* RemoteServiceManager::GattProfileService() {
  auto service_iter =
      std::find_if(services_.begin(), services_.end(), [](auto& s) {
        return s.second->uuid() == types::kGenericAttributeService;
      });
  return service_iter == services_.end() ? nullptr : service_iter->second.get();
}

void RemoteServiceManager::ConfigureServiceChangedNotifications(
    RemoteService* gatt_profile_service,
    att::ResultFunction<> result_callback) {
  auto self = weak_self_.GetWeakPtr();
  gatt_profile_service->DiscoverCharacteristics(
      [self, callback = std::move(result_callback)](
          att::Result<> status,
          const CharacteristicMap& characteristics) mutable {
        // The Client's Bearer may outlive this object.
        if (!self.is_alive()) {
          return;
        }

        if (bt_is_error(
                status,
                WARN,
                "gatt",
                "Error discovering GATT Profile service characteristics")) {
          callback(status);
          return;
        }

        RemoteService* profile_service = self->GattProfileService();
        PW_CHECK(profile_service);

        auto svc_changed_char_iter = std::find_if(
            characteristics.begin(),
            characteristics.end(),
            [](CharacteristicMap::const_reference c) {
              const CharacteristicData& data = c.second.first;
              return data.type == types::kServiceChangedCharacteristic;
            });

        // The Service Changed characteristic is optional, and its absence
        // implies that the set of GATT services on the server is fixed.
        if (svc_changed_char_iter == characteristics.end()) {
          callback(ToResult(HostError::kNotFound));
          return;
        }

        const bt::gatt::CharacteristicHandle svc_changed_char_handle =
            svc_changed_char_iter->first;

        auto notification_cb = [self](const ByteBuffer& value,
                                      bool /*maybe_truncated*/) {
          // The Client's Bearer may outlive this object.
          if (self.is_alive()) {
            self->OnServiceChangedNotification(value);
          }
        };

        // Don't save handler_id as notifications never need to be disabled.
        auto status_cb = [self, cb = std::move(callback)](
                             att::Result<> enable_status,
                             IdType /*handler_id*/) {
          // The Client's Bearer may outlive this object.
          if (!self.is_alive()) {
            return;
          }

          // If the Service Changed characteristic exists, notification support
          // is mandatory (Core Spec v5.2, Vol 3, Part G, Sec 7.1).
          if (bt_is_error(enable_status,
                          WARN,
                          "gatt",
                          "Enabling notifications of Service Changed "
                          "characteristic failed")) {
            cb(enable_status);
            return;
          }

          cb(fit::ok());
        };

        profile_service->EnableNotifications(svc_changed_char_handle,
                                             std::move(notification_cb),
                                             std::move(status_cb));
      });
}

void RemoteServiceManager::InitializeGattProfileService(
    att::ResultFunction<> init_callback) {
  auto self = weak_self_.GetWeakPtr();
  DiscoverGattProfileService([self, callback = std::move(init_callback)](
                                 att::Result<> discovery_status) mutable {
    // The Client's Bearer may outlive this object.
    if (!self.is_alive()) {
      return;
    }

    if (discovery_status.is_error()) {
      callback(discovery_status);
      return;
    }

    RemoteService* gatt_svc = self->GattProfileService();
    PW_CHECK(gatt_svc);
    self->ConfigureServiceChangedNotifications(
        gatt_svc,
        [self, cb = std::move(callback)](att::Result<> config_status) {
          // The Client's Bearer may outlive this object.
          if (!self.is_alive()) {
            return;
          }

          cb(config_status);
        });
  });
}

void RemoteServiceManager::DiscoverGattProfileService(
    att::ResultFunction<> callback) {
  auto self = weak_self_.GetWeakPtr();
  auto status_cb = [self, cb = std::move(callback)](att::Result<> status) {
    if (!self.is_alive()) {
      return;
    }

    if (bt_is_error(
            status, WARN, "gatt", "Error discovering GATT Profile service")) {
      cb(status);
      return;
    }

    // The GATT Profile service is optional, and its absence implies that the
    // set of GATT services on the server is fixed.
    if (self->services_.empty()) {
      cb(ToResult(HostError::kNotFound));
      return;
    }

    // At most one instance of the GATT Profile service may exist (Core Spec
    // v5.2, Vol 3, Part G, Sec 7).
    if (self->services_.size() > 1) {
      bt_log(WARN,
             "gatt",
             "Discovered (%zu) GATT Profile services, expected 1",
             self->services_.size());
      cb(ToResult(HostError::kFailed));
      return;
    }

    UUID uuid = self->services_.begin()->second->uuid();
    // The service UUID is filled in by Client based on the service discovery
    // request, so it should be the same as the requested UUID.
    PW_CHECK(uuid == types::kGenericAttributeService);

    cb(fit::ok());
  };
  ServiceCallback svc_cb = [self](const ServiceData& service_data) {
    // The Client's Bearer may outlive this object.
    // Stop discovery, as there is nowhere to add the service.
    if (!self.is_alive()) {
      return att::Result<>(ToResult(HostError::kFailed));
    }
    return self->AddService(service_data);
  };
  client_->DiscoverServicesWithUuids(ServiceKind::PRIMARY,
                                     std::move(svc_cb),
                                     std::move(status_cb),
                                     {types::kGenericAttributeService});
}

att::Result<> RemoteServiceManager::AddService(
    const ServiceData& service_data) {
  att::Handle handle = service_data.range_start;
  auto iter = services_.find(handle);
  if (iter != services_.end()) {
    bt_log(WARN,
           "gatt",
           "found duplicate service attribute handle! (%#.4x)",
           handle);
    return fit::ok();
  }

  // Bound the memory a peer can make us allocate by declaring a large number
  // of services. Returning an error stops service discovery.
  if (services_.size() >= kMaxRemoteServices) {
    bt_log(WARN,
           "gatt",
           "peer has more than %zu services (at %#.4x); stopping discovery",
           kMaxRemoteServices,
           handle);
    return ToResult(HostError::kOutOfMemory);
  }

  auto svc =
      std::make_unique<RemoteService>(service_data, client_->GetWeakPtr());
  if (!svc) {
    bt_log(DEBUG, "gatt", "failed to allocate RemoteService");
    return ToResult(HostError::kOutOfMemory);
  }

  services_[handle] = std::move(svc);
  return fit::ok();
}

void RemoteServiceManager::DiscoverPrimaryAndSecondaryServicesInRange(
    std::vector<UUID> service_uuids,
    att::Handle start,
    att::Handle end,
    ServiceCallback service_cb,
    att::ResultFunction<> status_callback) {
  auto self = weak_self_.GetWeakPtr();
  auto primary_discov_cb = [self,
                            service_uuids,
                            start,
                            end,
                            svc_cb = service_cb.share(),
                            status_cb = std::move(status_callback)](
                               att::Result<> primary_status) mutable {
    if (!self.is_alive() || primary_status.is_error()) {
      status_cb(primary_status);
      return;
    }

    auto secondary_discov_cb = [cb = std::move(status_cb)](
                                   att::Result<> secondary_status) mutable {
      // Not all GATT servers support the "secondary service" group type. We
      // suppress the "Unsupported Group Type" error code and simply report no
      // services instead of treating it as a fatal condition (errors propagated
      // up the stack from here will cause the connection to be terminated).
      if (secondary_status == ToResult(att::ErrorCode::kUnsupportedGroupType)) {
        bt_log(DEBUG,
               "gatt",
               "peer does not support secondary services; ignoring ATT error");
        secondary_status = fit::ok();
      }

      cb(secondary_status);
    };

    if (!service_uuids.empty()) {
      self->client_->DiscoverServicesWithUuidsInRange(
          ServiceKind::SECONDARY,
          start,
          end,
          std::move(svc_cb),
          std::move(secondary_discov_cb),
          std::move(service_uuids));
    } else {
      self->client_->DiscoverServicesInRange(ServiceKind::SECONDARY,
                                             start,
                                             end,
                                             std::move(svc_cb),
                                             std::move(secondary_discov_cb));
    }
  };

  if (!service_uuids.empty()) {
    client_->DiscoverServicesWithUuidsInRange(ServiceKind::PRIMARY,
                                              start,
                                              end,
                                              std::move(service_cb),
                                              std::move(primary_discov_cb),
                                              std::move(service_uuids));
  } else {
    client_->DiscoverServicesInRange(ServiceKind::PRIMARY,
                                     start,
                                     end,
                                     std::move(service_cb),
                                     std::move(primary_discov_cb));
  }
}

void RemoteServiceManager::ListServices(const std::vector<UUID>& uuids,
                                        ServiceListCallback callback) {
  ServiceListRequest request(std::move(callback), uuids);
  switch (init_state_) {
    case InitState::kUninitialized:
    case InitState::kInitializingGattProfile:
    case InitState::kDiscoveringInitialServices:
      pending_list_services_requests_.push(std::move(request));
      return;
    case InitState::kInitialized:
    case InitState::kFailed:
      request.Complete(fit::ok(), services_);
      return;
  }
}

RemoteService::WeakPtr RemoteServiceManager::FindService(att::Handle handle) {
  auto iter = services_.find(handle);
  return iter == services_.end() ? RemoteService::WeakPtr()
                                 : iter->second->GetWeakPtr();
}

void RemoteServiceManager::OnNotification(bool /*indication*/,
                                          att::Handle value_handle,
                                          const ByteBuffer& value,
                                          bool maybe_truncated) {
  if (services_.empty()) {
    bt_log(DEBUG, "gatt", "ignoring notification from unknown service");
    return;
  }

  // Find the service that |value_handle| belongs to: the service with the
  // largest start handle that is not greater than |value_handle|. The peer
  // controls |value_handle|, so it may be below the start handle of every
  // known service or fall in a gap between services.
  auto iter = services_.upper_bound(value_handle);
  if (iter == services_.begin() ||
      std::prev(iter)->second->info().range_end < value_handle) {
    bt_log(DEBUG,
           "gatt",
           "ignoring notification for handle %#.4x not in any service",
           value_handle);
    return;
  }

  auto& svc = std::prev(iter)->second;
  PW_DCHECK(value_handle >= svc->handle());
  PW_DCHECK(value_handle <= svc->info().range_end);
  svc->HandleNotification(value_handle, value, maybe_truncated);
}

void RemoteServiceManager::OnServiceChangedNotification(
    const ByteBuffer& buffer) {
  bt_log(DEBUG, "gatt", "received service changed notification");

  if (init_state_ == InitState::kFailed) {
    return;
  }

  if (buffer.size() != sizeof(ServiceChangedCharacteristicValue)) {
    bt_log(WARN,
           "gatt",
           "service changed notification value malformed; ignoring (size: %zu)",
           buffer.size());
    return;
  }

  ServiceChangedCharacteristicValue value;
  value.range_start_handle = pw::bytes::ConvertOrderFrom(
      cpp20::endian::little,
      buffer.ReadMember<
          &ServiceChangedCharacteristicValue::range_start_handle>());
  value.range_end_handle = pw::bytes::ConvertOrderFrom(
      cpp20::endian::little,
      buffer
          .ReadMember<&ServiceChangedCharacteristicValue::range_end_handle>());
  if (value.range_start_handle > value.range_end_handle) {
    bt_log(
        WARN,
        "gatt",
        "service changed notification value malformed; ignoring (start > end)");
    return;
  }

  if (next_service_change_.has_value()) {
    // Coalesce pending Service Changed notifications into a single handle
    // range.
    next_service_change_->range_start_handle =
        std::min(att::Handle{next_service_change_->range_start_handle},
                 att::Handle{value.range_start_handle});
    next_service_change_->range_end_handle =
        std::max(att::Handle{next_service_change_->range_end_handle},
                 att::Handle{value.range_end_handle});
    bt_log(DEBUG,
           "gatt",
           "coalesced service changed notification into pending range");
  } else {
    next_service_change_ = value;
  }

  // Bonded devices may send service changed notifications upon connection if
  // services changed while the device was disconnected (Core Spec v5.3, Vol 3,
  // Part G, Sec 7.1). These notifications may be received during the initial
  // service discovery procedure. Queue the service changes and process them as
  // the last step of initialization.
  if (init_state_ != InitState::kInitialized) {
    bt_log(DEBUG,
           "gatt",
           "Received service changed notification before RemoteServiceManager "
           "initialization complete; queueing.");
    return;
  }

  MaybeRunNextProcedure();
}

void RemoteServiceManager::StartNextServiceChanged() {
  PW_CHECK(next_service_change_.has_value());
  PW_CHECK(!current_service_change_.has_value());
  PW_CHECK(!current_discovery_.has_value());

  bt_log(DEBUG, "gatt", "handling next Service Changed notification");

  const ServiceChangedCharacteristicValue value = *next_service_change_;
  next_service_change_.reset();
  // Services outside of the changed range are unaffected, so only the
  // remaining capacity is available to services in the changed range.
  const size_t services_in_range = static_cast<size_t>(
      std::distance(services_.lower_bound(value.range_start_handle),
                    services_.upper_bound(value.range_end_handle)));
  const size_t services_outside_range = services_.size() - services_in_range;
  PW_DCHECK(services_outside_range <= kMaxRemoteServices);
  current_service_change_ = ServiceChangedState{
      value,
      /*services=*/{},
      /*max_services=*/kMaxRemoteServices - services_outside_range,
      /*exceeded_max_services=*/false};

  auto self = weak_self_.GetWeakPtr();
  ServiceCallback svc_cb = [self](const ServiceData& service_data) {
    // Stop discovery, as there is nowhere to add the service.
    if (!self.is_alive()) {
      return att::Result<>(ToResult(HostError::kFailed));
    }
    PW_CHECK(self->current_service_change_.has_value());
    ServiceChangedState& service_change = *self->current_service_change_;
    // gatt::Client verifies that service discovery results are in the
    // requested range.
    PW_CHECK(service_data.range_start >=
             service_change.value.range_start_handle);
    PW_CHECK(service_data.range_start <= service_change.value.range_end_handle);
    // Returning an error stops service discovery.
    if (service_change.services.size() >= service_change.max_services) {
      bt_log(WARN,
             "gatt",
             "Service Changed would exceed %zu services (at %#.4x); stopping "
             "discovery",
             kMaxRemoteServices,
             service_data.range_start);
      service_change.exceeded_max_services = true;
      return att::Result<>(ToResult(HostError::kOutOfMemory));
    }
    service_change.services.emplace(service_data.range_start, service_data);
    return att::Result<>(fit::ok());
  };

  att::ResultFunction<> status_cb = [self](att::Result<> status) mutable {
    if (!self.is_alive()) {
      return;
    }

    PW_CHECK(self->current_service_change_.has_value());
    if (self->current_service_change_->exceeded_max_services ||
        status == ToResult(HostError::kOutOfMemory)) {
      self->OnFatalError(att::Error(HostError::kOutOfMemory));
      return;
    }

    if (!bt_is_error(
            status,
            WARN,
            "gatt",
            "service discovery for service changed notification failed")) {
      self->ProcessServiceChangedDiscoveryResults(
          self->current_service_change_.value());
    }

    if (!self.is_alive()) {
      return;
    }

    self->current_service_change_.reset();
    self->MaybeRunNextProcedure();
  };

  DiscoverPrimaryAndSecondaryServicesInRange(
      /*service_uuids=*/{},
      current_service_change_->value.range_start_handle,
      current_service_change_->value.range_end_handle,
      std::move(svc_cb),
      std::move(status_cb));
}

void RemoteServiceManager::OnFatalError(att::Error error) {
  bt_log(WARN, "gatt", "fatal service discovery error: %s", bt_str(error));

  // Drop active and pending procedures. The peer's services can no longer be
  // kept in sync, so the connection is expected to be closed.
  current_service_change_.reset();
  next_service_change_.reset();
  current_discovery_.reset();
  pending_discovery_.reset();

  if (init_state_ == InitState::kDiscoveringInitialServices) {
    CompleteInitialization(fit::error(error));
    return;
  }

  init_state_ = InitState::kFailed;

  if (fatal_error_callback_) {
    auto fatal_cb = std::move(fatal_error_callback_);
    fatal_cb(error);
  }
}

void RemoteServiceManager::ProcessServiceChangedDiscoveryResults(
    const ServiceChangedState& service_changed) {
  std::vector<ServiceMap::iterator> removed_iters;
  std::vector<ServiceData> added_data;
  std::vector<std::pair<ServiceMap::iterator, ServiceData>>
      modified_iters_and_data;
  CalculateServiceChanges(
      service_changed, removed_iters, added_data, modified_iters_and_data);

  bt_log(INFO,
         "gatt",
         "service changed notification added %zu, removed %zu, and modified "
         "%zu services",
         added_data.size(),
         removed_iters.size(),
         modified_iters_and_data.size());

  auto self = weak_self_.GetWeakPtr();

  std::vector<att::Handle> removed_service_handles;
  for (ServiceMap::iterator& service_iter : removed_iters) {
    removed_service_handles.push_back(service_iter->first);
    service_iter->second->set_service_changed(true);
    services_.erase(service_iter);
    if (!self.is_alive()) {
      return;
    }
  }

  ServiceList modified_services;
  modified_services.reserve(modified_iters_and_data.size());
  for (auto& [service_iter, new_service_data] : modified_iters_and_data) {
    if (service_iter->second->uuid() == types::kGenericAttributeService) {
      // The specification is ambiguous about what to do if the GATT Profile
      // Service changes, but it implies that it means the Database Hash or
      // Server Supported Features values have changed. At the very least, the
      // Service Changed Characteristic is not supposed to change if the server
      // is bonded with any client. We don't want to reset the service and
      // potentially miss notifications until characteristics have been
      // rediscovered. See Core Spec v5.3, Vol 3, Part G, Sec 7.1.
      bt_log(INFO,
             "gatt",
             "GATT Profile Service changed; assuming same characteristics "
             "(server values probably "
             "changed)");
      modified_services.push_back(service_iter->second->GetWeakPtr());
      continue;
    }

    // Destroy the old service and replace with a new service in order to easily
    // cancel ongoing procedures and ensure clients handle service change. The
    // new service is put in place first so that callbacks run by the old
    // service's destructor don't observe an empty map entry.
    service_iter->second->set_service_changed(true);
    auto new_service = std::make_unique<RemoteService>(new_service_data,
                                                       client_->GetWeakPtr());
    PW_CHECK(new_service->handle() == service_iter->first);
    modified_services.push_back(new_service->GetWeakPtr());
    std::unique_ptr<RemoteService> old_service =
        std::exchange(service_iter->second, std::move(new_service));
    old_service.reset();
    if (!self.is_alive()) {
      return;
    }
  }

  ServiceList added_services;
  added_services.reserve(added_data.size());
  for (ServiceData service_data : added_data) {
    // StartNextServiceChanged() limits the number of discovered services such
    // that the result fits.
    PW_DCHECK(services_.size() < kMaxRemoteServices);
    auto service =
        std::make_unique<RemoteService>(service_data, client_->GetWeakPtr());
    added_services.push_back(service->GetWeakPtr());
    auto [_, inserted] =
        services_.try_emplace(service->handle(), std::move(service));
    PW_CHECK(inserted,
             "service with handle (%#.4x) already exists",
             service->handle());
  }

  // Skip notifying the service watcher callback during initialization as it
  // will be notified in CompleteInitialization().
  if (init_state_ == InitState::kInitialized && svc_watcher_) {
    svc_watcher_(std::move(removed_service_handles),
                 std::move(added_services),
                 std::move(modified_services));
  }
}

void RemoteServiceManager::CalculateServiceChanges(
    const ServiceChangedState& service_changed,
    std::vector<ServiceMap::iterator>& removed_services,
    std::vector<ServiceData>& added_services,
    std::vector<std::pair<ServiceMap::iterator, ServiceData>>&
        modified_services) {
  // iterator to first service greater than or equal to the start of the
  // affected range.
  auto services_iter =
      services_.lower_bound(service_changed.value.range_start_handle);
  // iterator to first service greater than the end of the affected range.
  auto services_end =
      services_.upper_bound(service_changed.value.range_end_handle);
  auto new_services_iter = service_changed.services.begin();
  auto new_services_end = service_changed.services.end();

  // Iterate through the lists of services and calculate the difference.  Both
  // the old and new services are stored in ordered maps, so we can iterate
  // through both linearly in one pass.
  while (services_iter != services_end &&
         new_services_iter != new_services_end) {
    if (services_iter->first < new_services_iter->first) {
      removed_services.push_back(services_iter);
      services_iter++;
    } else if (services_iter->first == new_services_iter->first) {
      if (services_iter->second->uuid() == new_services_iter->second.type) {
        // Assume service with same handle & UUID has been modified, since all
        // services in the Service Change range must be affected, by definition:
        // "The Service Changed Characteristic Value [...] indicates the
        // beginning and ending Attribute Handles affected by an addition,
        // removal, or modification to a GATT-based service on the server" (Core
        // Spec v5.3, Vol 3, Part G, Sec 7.1).
        modified_services.emplace_back(services_iter,
                                       new_services_iter->second);
      } else {
        // A new service has been added with the same handle but different type.
        removed_services.push_back(services_iter);
        added_services.push_back(new_services_iter->second);
      }
      services_iter++;
      new_services_iter++;
    } else {
      added_services.push_back(new_services_iter->second);
      new_services_iter++;
    }
  }

  // Remaining old services must have been removed.
  while (services_iter != services_end) {
    removed_services.push_back(services_iter);
    services_iter++;
  }

  // Remaining new services must have been added.
  if (new_services_iter != new_services_end) {
    std::transform(
        new_services_iter,
        new_services_end,
        std::back_inserter(added_services),
        [](const std::map<att::Handle, ServiceData>::value_type& value) {
          return value.second;
        });
  }
}

}  // namespace bt::gatt::internal
