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

#include "pw_bluetooth_sapphire/internal/host/gap/low_energy_advertising_manager.h"

#include <pw_assert/check.h>

#include <chrono>

#include "pw_bluetooth_sapphire/internal/host/common/log.h"
#include "pw_bluetooth_sapphire/internal/host/hci-spec/constants.h"

namespace bt::gap {
namespace {

constexpr const char* kInspectAdvertisingPropertyName = "advertising";
constexpr const char* kInspectFailedCountPropertyName = "failed_count";
constexpr const char* kInspectAdvertisementsNodeName = "advertisements";
constexpr const char* kInspectAdvertisementNodePrefix = "advertisement_";
constexpr const char* kInspectIdPropertyName = "id";
constexpr const char* kInspectTimePropertyName = "@time";
constexpr const char* kInspectIntervalPropertyName = "interval";
constexpr const char* kInspectIntervalMinMsPropertyName = "interval_min_ms";
constexpr const char* kInspectIntervalMaxMsPropertyName = "interval_max_ms";
constexpr const char* kInspectConnectablePropertyName = "connectable";
constexpr const char* kInspectExtendedPduPropertyName = "extended_pdu";
constexpr const char* kInspectAnonymousPropertyName = "anonymous";
constexpr const char* kInspectIncludeAdvTxPowerLevelPropertyName =
    "include_adv_tx_power_level";
constexpr const char* kInspectIncludeScanRspTxPowerLevelPropertyName =
    "include_scan_rsp_tx_power_level";
constexpr const char* kInspectAddressTypePropertyName = "address_type";
constexpr const char* kInspectMaxTxPowerPropertyName = "max_tx_power";

// Core Spec v5.4, Vol 4, Part E, Sec 7.8.5 / 7.8.53: Time = N * 0.625 ms.
constexpr double kAdvertisingIntervalToMs = 0.625;

const char* AdvertisingIntervalToString(AdvertisingInterval interval) {
  switch (interval) {
    case AdvertisingInterval::FAST1:
      return "FAST1";
    case AdvertisingInterval::FAST2:
      return "FAST2";
    case AdvertisingInterval::SLOW:
      return "SLOW";
  }
  return "UNKNOWN";
}

const char* AddressTypeToString(DeviceAddress::Type type) {
  switch (type) {
    case DeviceAddress::Type::kLEPublic:
      return "public";
    case DeviceAddress::Type::kLERandom:
      return "random";
    case DeviceAddress::Type::kLEAnonymous:
      return "anonymous";
    case DeviceAddress::Type::kBREDR:
      return "bredr";
  }
  return "unknown";
}

}  // namespace

AdvertisementInstance::AdvertisementInstance() : id_(kInvalidAdvertisementId) {}

AdvertisementInstance::AdvertisementInstance(
    AdvertisementId advertisement_id,
    fit::function<void(AdvertisementId)> stop_advertising)
    : id_(advertisement_id), stop_advertising_(std::move(stop_advertising)) {
  PW_DCHECK(id_ != kInvalidAdvertisementId);
  PW_DCHECK(stop_advertising_ != nullptr);
}

AdvertisementInstance::~AdvertisementInstance() { Reset(); }

void AdvertisementInstance::Move(AdvertisementInstance* other) {
  // Destroy the old advertisement instance if active and clear the contents.
  Reset();

  // Transfer the old data over and clear |other| so that it no longer owns its
  // advertisement.
  stop_advertising_ = std::move(other->stop_advertising_);
  id_ = other->id_;
  other->id_ = kInvalidAdvertisementId;
}

void AdvertisementInstance::Reset() {
  if (stop_advertising_ && id_ != kInvalidAdvertisementId) {
    stop_advertising_(id_);
  }

  stop_advertising_ = nullptr;
  id_ = kInvalidAdvertisementId;
}

void LowEnergyAdvertisingManager::ActiveAdvertisement::AttachInspect(
    inspect::Node& parent) {
  if (!parent) {
    inspect_node = inspect::Node();
    return;
  }
  inspect_node =
      parent.CreateChild(parent.UniqueName(kInspectAdvertisementNodePrefix));
  inspect_node.RecordString(kInspectIdPropertyName, id.ToString());
  inspect_node.RecordInt(kInspectTimePropertyName,
                         std::chrono::duration_cast<std::chrono::nanoseconds>(
                             start_time.time_since_epoch())
                             .count());
  inspect_node.RecordString(kInspectIntervalPropertyName,
                            AdvertisingIntervalToString(interval));
  inspect_node.RecordDouble(
      kInspectIntervalMinMsPropertyName,
      static_cast<double>(options.interval.min()) * kAdvertisingIntervalToMs);
  inspect_node.RecordDouble(
      kInspectIntervalMaxMsPropertyName,
      static_cast<double>(options.interval.max()) * kAdvertisingIntervalToMs);
  inspect_node.RecordBool(kInspectConnectablePropertyName, connectable);
  inspect_node.RecordBool(kInspectExtendedPduPropertyName,
                          options.extended_pdu);
  inspect_node.RecordBool(kInspectAnonymousPropertyName, options.anonymous);
  inspect_node.RecordBool(kInspectIncludeAdvTxPowerLevelPropertyName,
                          options.include_adv_tx_power_level);
  inspect_node.RecordBool(kInspectIncludeScanRspTxPowerLevelPropertyName,
                          options.include_scan_rsp_tx_power_level);
  inspect_node.RecordString(kInspectAddressTypePropertyName,
                            AddressTypeToString(address_type));
  if (options.max_tx_power !=
      hci_spec::kLEExtendedAdvertisingTxPowerNoPreference) {
    inspect_node.RecordInt(kInspectMaxTxPowerPropertyName,
                           options.max_tx_power);
  }
}

LowEnergyAdvertisingManager::LowEnergyAdvertisingManager(
    hci::LowEnergyAdvertiser* advertiser,
    hci::LocalAddressDelegate* local_addr_delegate,
    pw::async::Dispatcher& dispatcher)
    : advertiser_(advertiser),
      local_addr_delegate_(local_addr_delegate),
      dispatcher_(dispatcher),
      weak_self_(this) {
  PW_DCHECK(advertiser_);
  PW_DCHECK(local_addr_delegate_);
}

void LowEnergyAdvertisingManager::AttachInspect(inspect::Node& parent,
                                                std::string name) {
  inspect_node_ = parent.CreateChild(name);
  advertising_.AttachInspect(inspect_node_, kInspectAdvertisingPropertyName);
  failed_count_.AttachInspect(inspect_node_, kInspectFailedCountPropertyName);
  advertisements_node_ =
      inspect_node_.CreateChild(kInspectAdvertisementsNodeName);
  for (auto& [_, active_adv] : active_advertisements_) {
    active_adv.AttachInspect(advertisements_node_);
  }
}

bool LowEnergyAdvertisingManager::RemoveActiveAdvertisement(
    AdvertisementId id) {
  if (active_advertisements_.erase(id) == 0u) {
    return false;
  }
  advertising_.Set(!active_advertisements_.empty());
  return true;
}

void LowEnergyAdvertisingManager::set_slow_advertising_interval(uint32_t min,
                                                                uint32_t max) {
  if (min == 0 || max == 0) {
    bt_log(INFO,
           "gap-le",
           "ignoring request: no advertising interval configuration provided, "
           "using current values [%#.4x, %#.4x]",
           slow_interval_.min(),
           slow_interval_.max());
    return;
  }

  uint32_t limit_min = advertiser_->IsExtendedAdvertiser()
                           ? hci_spec::kLEExtendedAdvertisingIntervalMin
                           : hci_spec::kLEAdvertisingIntervalMin;
  uint32_t limit_max = advertiser_->IsExtendedAdvertiser()
                           ? hci_spec::kLEExtendedAdvertisingIntervalMax
                           : hci_spec::kLEAdvertisingIntervalMax;

  if (min < limit_min || max > limit_max || min > max) {
    bt_log(
        WARN,
        "gap-le",
        "ignoring request: advertising interval out of range: [%#.4x, %#.4x] "
        "(range: [%#.4x, %#.4x]) (current: [%#.4x, %#.4x])",
        min,
        max,
        limit_min,
        limit_max,
        slow_interval_.min(),
        slow_interval_.max());
    return;
  }

  bt_log(INFO,
         "gap-le",
         "setting slow advertising interval to [%#.4x, %#.4x]",
         min,
         max);
  slow_interval_ = {min, max};
}

void LowEnergyAdvertisingManager::set_fast_advertising_interval(uint32_t min,
                                                                uint32_t max) {
  if (min == 0 || max == 0) {
    bt_log(INFO,
           "gap-le",
           "ignoring request: no advertising interval configuration provided, "
           "using current values [%#.4x, %#.4x]",
           fast_interval_.min(),
           fast_interval_.max());
    return;
  }

  uint32_t limit_min = advertiser_->IsExtendedAdvertiser()
                           ? hci_spec::kLEExtendedAdvertisingIntervalMin
                           : hci_spec::kLEAdvertisingIntervalMin;
  uint32_t limit_max = advertiser_->IsExtendedAdvertiser()
                           ? hci_spec::kLEExtendedAdvertisingIntervalMax
                           : hci_spec::kLEAdvertisingIntervalMax;

  if (min < limit_min || max > limit_max || min > max) {
    bt_log(
        WARN,
        "gap-le",
        "ignoring request: advertising interval out of range: [%#.4x, %#.4x] "
        "(range: [%#.4x, %#.4x]) (current: [%#.4x, %#.4x])",
        min,
        max,
        limit_min,
        limit_max,
        fast_interval_.min(),
        fast_interval_.max());
    return;
  }

  bt_log(INFO,
         "gap-le",
         "setting fast advertising interval to [%#.4x, %#.4x]",
         min,
         max);
  fast_interval_ = {min, max};
}

void LowEnergyAdvertisingManager::set_very_fast_advertising_interval(
    uint32_t min, uint32_t max) {
  if (min == 0 || max == 0) {
    bt_log(INFO,
           "gap-le",
           "ignoring request: no advertising interval configuration provided, "
           "using current values [%#.4x, %#.4x]",
           very_fast_interval_.min(),
           very_fast_interval_.max());
    return;
  }

  uint32_t limit_min = advertiser_->IsExtendedAdvertiser()
                           ? hci_spec::kLEExtendedAdvertisingIntervalMin
                           : hci_spec::kLEAdvertisingIntervalMin;
  uint32_t limit_max = advertiser_->IsExtendedAdvertiser()
                           ? hci_spec::kLEExtendedAdvertisingIntervalMax
                           : hci_spec::kLEAdvertisingIntervalMax;

  if (min < limit_min || max > limit_max || min > max) {
    bt_log(
        WARN,
        "gap-le",
        "ignoring request: advertising interval out of range: [%#.4x, %#.4x] "
        "(range: [%#.4x, %#.4x]) (current: [%#.4x, %#.4x])",
        min,
        max,
        limit_min,
        limit_max,
        very_fast_interval_.min(),
        very_fast_interval_.max());
    return;
  }

  bt_log(INFO,
         "gap-le",
         "setting very fast advertising interval to [%#.4x, %#.4x]",
         min,
         max);
  very_fast_interval_ = {min, max};
}

void LowEnergyAdvertisingManager::set_slow_adv_max_tx_power(int8_t power) {
  if ((power < hci_spec::kLEAdvertisingTxPowerMin ||
       power > hci_spec::kLEAdvertisingTxPowerMax) &&
      power != hci_spec::kLEExtendedAdvertisingTxPowerNoPreference) {
    bt_log(INFO,
           "gap-le",
           "ignoring request: max tx power out of range: %#.4x "
           "(range: [%#.4x, %#.4x]) (current: %#.4x)",
           power,
           hci_spec::kLEAdvertisingTxPowerMin,
           hci_spec::kLEAdvertisingTxPowerMax,
           slow_adv_max_tx_power_);

    return;
  }

  bt_log(INFO, "gap-le", "setting slow max advertising tx power to %d", power);
  slow_adv_max_tx_power_ = power;
}

void LowEnergyAdvertisingManager::set_fast_adv_max_tx_power(int8_t power) {
  if ((power < hci_spec::kLEAdvertisingTxPowerMin ||
       power > hci_spec::kLEAdvertisingTxPowerMax) &&
      power != hci_spec::kLEExtendedAdvertisingTxPowerNoPreference) {
    bt_log(INFO,
           "gap-le",
           "ignoring request: max tx power out of range: %#.4x "
           "(range: [%#.4x, %#.4x]) (current: %#.4x)",
           power,
           hci_spec::kLEAdvertisingTxPowerMin,
           hci_spec::kLEAdvertisingTxPowerMax,
           fast_adv_max_tx_power_);

    return;
  }

  bt_log(INFO, "gap-le", "setting fast max advertising tx power to %d", power);
  fast_adv_max_tx_power_ = power;
}

void LowEnergyAdvertisingManager::set_very_fast_adv_max_tx_power(int8_t power) {
  if ((power < hci_spec::kLEAdvertisingTxPowerMin ||
       power > hci_spec::kLEAdvertisingTxPowerMax) &&
      power != hci_spec::kLEExtendedAdvertisingTxPowerNoPreference) {
    bt_log(INFO,
           "gap-le",
           "ignoring request: max tx power out of range: %#.4x "
           "(range: [%#.4x, %#.4x]) (current: %#.4x)",
           power,
           hci_spec::kLEAdvertisingTxPowerMin,
           hci_spec::kLEAdvertisingTxPowerMax,
           very_fast_adv_max_tx_power_);

    return;
  }

  bt_log(INFO,
         "gap-le",
         "setting very fast max advertising tx power to %d",
         power);
  very_fast_adv_max_tx_power_ = power;
}

void LowEnergyAdvertisingManager::StartAdvertising(
    AdvertisingData data,
    AdvertisingData scan_rsp,
    ConnectionCallback connect_callback,
    AdvertisingInterval interval,
    bool extended_pdu,
    bool anonymous,
    bool include_adv_tx_power_level,
    bool include_scan_rsp_tx_power_level,
    std::optional<DeviceAddress::Type> address_type,
    AdvertisingStatusCallback status_callback) {
  // Anonymous advertisements omit the local device address, so requesting a
  // specific non-anonymous address type is contradictory.
  if (anonymous && address_type.has_value() &&
      *address_type != DeviceAddress::Type::kLEAnonymous) {
    bt_log(DEBUG,
           "gap-le",
           "Cannot specify a non-anonymous address type for anonymous "
           "advertising");
    failed_count_.Add();
    status_callback(AdvertisementInstance(),
                    ToResult(HostError::kInvalidParameters));
    return;
  }

  if (!anonymous && address_type == DeviceAddress::Type::kLEAnonymous) {
    bt_log(DEBUG,
           "gap-le",
           "Cannot use kLEAnonymous address type without anonymous "
           "advertising");
    failed_count_.Add();
    status_callback(AdvertisementInstance(),
                    ToResult(HostError::kInvalidParameters));
    return;
  }

  const bool connectable = static_cast<bool>(connect_callback);

  // Core Spec v5.1, Vol 3, Part C, Appendix A recommends the FAST1 parameters
  // for connectable advertising and FAST2 parameters for non-connectable
  // advertising. Some Bluetooth controllers reject the FAST1 parameters for
  // non-connectable advertising, hence we fall back to FAST2 in that case.
  if (interval == AdvertisingInterval::FAST1 && !connectable) {
    interval = AdvertisingInterval::FAST2;
  }

  hci::AdvertisingIntervalRange interval_range = slow_interval_;
  int8_t tx_power = hci_spec::kLEExtendedAdvertisingTxPowerNoPreference;
  switch (interval) {
    case AdvertisingInterval::FAST1:
      interval_range = very_fast_interval_;
      tx_power = very_fast_adv_max_tx_power_;
      break;
    case AdvertisingInterval::FAST2:
      interval_range = fast_interval_;
      tx_power = fast_adv_max_tx_power_;
      break;
    case AdvertisingInterval::SLOW:
      interval_range = slow_interval_;
      tx_power = slow_adv_max_tx_power_;
      break;
  }

  // Core Spec v7.0, Vol 3, Part C, Section 9.1.1.2: Anonymous advertising is a
  // Broadcast mode procedure and shall not set LE General Discoverable Mode or
  // LE Limited Discoverable Mode in the Flags AD type. Per CSS v9, Part A,
  // Section 1.3.1, all 0x00 octets after the last non-zero octet must be
  // omitted, so omit the Flags AD type entirely when no flag bits are set.
  std::optional<AdvFlags> flags =
      anonymous ? std::nullopt
                : std::optional<AdvFlags>(AdvFlag::kLEGeneralDiscoverableMode);
  hci::LowEnergyAdvertiser::AdvertisingOptions options(
      interval_range,
      flags,
      extended_pdu,
      anonymous,
      include_adv_tx_power_level,
      include_scan_rsp_tx_power_level,
      tx_power);

  auto self = weak_self_.GetWeakPtr();

  auto start_advertising =
      [self,
       advertising_data = std::move(data),
       scan_response = std::move(scan_rsp),
       interval,
       options,
       connectable,
       connect_cb = std::move(connect_callback),
       status_cb = std::move(status_callback)](
          fit::result<HostError, const DeviceAddress> result) mutable {
        if (!self.is_alive()) {
          return;
        }

        if (result.is_error()) {
          self->failed_count_.Add();
          status_cb(AdvertisementInstance(), fit::error(result.error_value()));
          return;
        }

        const DeviceAddress::Type resolved_address_type = result.value().type();

        hci::LowEnergyAdvertiser::ConnectionCallback adv_conn_cb;
        if (connect_cb) {
          adv_conn_cb = [self, on_connect_cb = std::move(connect_cb)](
                            hci::AdvertisementId advertisement_id, auto link) {
            bt_log(DEBUG, "gap-le", "received new connection");

            if (!self.is_alive()) {
              return;
            }

            const bool removed =
                self->RemoveActiveAdvertisement(advertisement_id);
            if (removed && self->on_advertising_stopped_cb_) {
              self->on_advertising_stopped_cb_();
            }
            if (!self.is_alive()) {
              return;
            }

            on_connect_cb(advertisement_id, std::move(link));
          };
        }
        auto status_cb_wrapper =
            [self,
             interval,
             options,
             connectable,
             resolved_address_type,
             result_cb = std::move(status_cb)](
                hci::Result<hci::AdvertisementId> status) mutable {
              if (!self.is_alive()) {
                return;
              }

              if (status.is_error()) {
                self->failed_count_.Add();
                result_cb(AdvertisementInstance(), status.take_error());
                return;
              }

              const AdvertisementId adv_id = status.value();
              ActiveAdvertisement active_adv{
                  .id = adv_id,
                  .start_time = self->dispatcher_.now(),
                  .interval = interval,
                  .options = options,
                  .connectable = connectable,
                  .address_type = resolved_address_type,
                  .inspect_node = {},
              };
              auto [iter, inserted] = self->active_advertisements_.try_emplace(
                  adv_id, std::move(active_adv));
              PW_DCHECK(inserted);
              iter->second.AttachInspect(self->advertisements_node_);
              self->advertising_.Set(!self->active_advertisements_.empty());

              auto stop_advertising_cb = [self](AdvertisementId stop_id) {
                if (!self.is_alive()) {
                  return;
                }
                if (!self->RemoveActiveAdvertisement(stop_id)) {
                  return;
                }
                self->advertiser_->StopAdvertising(stop_id);
                if (self.is_alive() && self->on_advertising_stopped_cb_) {
                  self->on_advertising_stopped_cb_();
                }
              };
              result_cb(
                  AdvertisementInstance(adv_id, std::move(stop_advertising_cb)),
                  fit::ok());
            };

        self->advertiser_->StartAdvertising(result.value(),
                                            advertising_data,
                                            scan_response,
                                            options,
                                            std::move(adv_conn_cb),
                                            std::move(status_cb_wrapper));
      };

  // Anonymous advertisements omit the advertiser's address, so skip querying
  // |local_addr_delegate_| to avoid unnecessary RPA refreshes.
  if (anonymous) {
    start_advertising(
        fit::ok(DeviceAddress(DeviceAddress::Type::kLEAnonymous, {0})));
    return;
  }

  // TODO: https://fxbug.dev/42083437 - The address used for legacy advertising
  // must be coordinated via |local_addr_delegate_| however a unique address can
  // be generated and assigned to each advertising set when the controller
  // supports 5.0 extended advertising. hci::LowEnergyAdvertiser needs to be
  // revised to not use device addresses to distinguish between advertising
  // instances especially since |local_addr_delegate_| is likely to return the
  // same address if called frequently.
  //
  // Revisit this logic when multi-advertising is supported.
  local_addr_delegate_->EnsureLocalAddress(address_type,
                                           std::move(start_advertising));
}

}  // namespace bt::gap
