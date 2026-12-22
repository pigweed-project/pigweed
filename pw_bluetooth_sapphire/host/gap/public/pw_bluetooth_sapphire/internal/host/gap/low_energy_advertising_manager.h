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

#pragma once
#include <lib/fit/function.h>
#include <pw_async/dispatcher.h>
#include <pw_chrono/system_clock.h>
#include <pw_function/function.h>

#include <string>
#include <unordered_map>

#include "pw_bluetooth_sapphire/internal/host/common/advertising_data.h"
#include "pw_bluetooth_sapphire/internal/host/common/identifier.h"
#include "pw_bluetooth_sapphire/internal/host/common/inspect.h"
#include "pw_bluetooth_sapphire/internal/host/common/inspectable.h"
#include "pw_bluetooth_sapphire/internal/host/common/log.h"
#include "pw_bluetooth_sapphire/internal/host/common/metrics.h"
#include "pw_bluetooth_sapphire/internal/host/common/weak_self.h"
#include "pw_bluetooth_sapphire/internal/host/gap/gap.h"
#include "pw_bluetooth_sapphire/internal/host/hci-spec/constants.h"
#include "pw_bluetooth_sapphire/internal/host/hci/low_energy_advertiser.h"
#include "pw_bluetooth_sapphire/internal/host/hci/low_energy_connection.h"

namespace bt {

namespace hci {
class Connection;
class LocalAddressDelegate;
class Transport;
}  // namespace hci

namespace gap {

using AdvertisementId = bt::AdvertisementId;
inline constexpr AdvertisementId kInvalidAdvertisementId(0u);

class LowEnergyAdvertisingManager;

// Represents an active advertising instance. Stops the associated advertisement
// upon destruction.
class AdvertisementInstance final {
 public:
  // The default constructor initializes an instance with an invalid ID.
  AdvertisementInstance();

  AdvertisementInstance(AdvertisementId advertisement_id,
                        fit::function<void(AdvertisementId)> stop_advertising);

  AdvertisementInstance(AdvertisementInstance&& other) { Move(&other); }
  AdvertisementInstance& operator=(AdvertisementInstance&& other) {
    Move(&other);
    return *this;
  }

  ~AdvertisementInstance();

  AdvertisementId id() const { return id_; }

 private:
  void Move(AdvertisementInstance* other);
  void Reset();

  AdvertisementId id_;
  fit::function<void(AdvertisementId)> stop_advertising_;

  BT_DISALLOW_COPY_AND_ASSIGN_ALLOW_MOVE(AdvertisementInstance);
};

// Enum values for determining the advertising interval range. These ranges come
// from Core Spec v5.1, Vol 3, Part C, Appendix A (see also the
// constants defined in gap.h).
enum class AdvertisingInterval {
  FAST1,
  FAST2,
  SLOW,
};

class LowEnergyAdvertisingManager final {
 public:
  LowEnergyAdvertisingManager(hci::LowEnergyAdvertiser* advertiser,
                              hci::LocalAddressDelegate* local_addr_delegate,
                              pw::async::Dispatcher& dispatcher);
  ~LowEnergyAdvertisingManager() = default;

  // Attach LowEnergyAdvertisingManager inspect node as a child node of |parent|
  // with the name |name|.
  void AttachInspect(inspect::Node& parent, std::string name);

  // Returns true if the controller is currently advertising.
  bool advertising() const { return advertiser_->IsAdvertising(); }

  // Asynchronously attempts to start advertising a set of |data| with
  // additional scan response data |scan_rsp|.
  //
  // If |connect_callback| is provided, the advertisement will be connectable
  // and it will be called with the returned advertisement_id and a pointer to
  // the new connection, at which point the advertisement will have been
  // stopped.
  //
  // Fails with HostError::kInvalidParameters if the parameters represent an
  // invalid advertisement:
  //  * if |anonymous| is true and |address_type| specifies a non-anonymous
  //    address type
  //  * if |anonymous| is false and |address_type| is kLEAnonymous
  //  * if |anonymous| is true and |connect_callback| is set, |scan_rsp| or
  //    |include_scan_rsp_tx_power_level| is set, or |extended_pdu| is false
  //    (note: on controllers without extended advertising support,
  //    HostError::kNotSupported takes precedence for these HCI-validated
  //    checks)
  //
  // When |anonymous| is true, local address lookup via the LocalAddressDelegate
  // is skipped and the Flags AD type is omitted (Broadcast mode, CSS v9 Part A
  // Section 1.3.1).
  //
  // If |include_adv_tx_power_level| is true, the controller's TX power level
  // is included in the advertising data. If |include_scan_rsp_tx_power_level|
  // is true, the controller's TX power level is included in the scan response
  // data.
  //
  // |status_callback| may be called synchronously within this function.
  // |status_callback| provides one of:
  //  - an |advertisement_id|, which can be used to stop advertising
  //    or disambiguate calls to |callback|, and a success |status|.
  //  - kInvalidAdvertisementId and an error indication in |status|:
  //    * HostError::kInvalidParameters if the advertising parameters
  //      are invalid (e.g. |data| is too large).
  //    * HostError::kNotSupported if another set cannot be advertised
  //      or if the requested parameters are not supported by the hardware.
  //    * HostError::kProtocolError with a HCI error reported from
  //      the controller, otherwise.
  using ConnectionCallback =
      fit::function<void(AdvertisementId advertisement_id,
                         std::unique_ptr<hci::LowEnergyConnection> link)>;
  using AdvertisingStatusCallback =
      fit::function<void(AdvertisementInstance instance, hci::Result<> status)>;
  void StartAdvertising(AdvertisingData data,
                        AdvertisingData scan_rsp,
                        ConnectionCallback connect_callback,
                        AdvertisingInterval interval,
                        bool extended_pdu,
                        bool anonymous,
                        bool include_adv_tx_power_level,
                        bool include_scan_rsp_tx_power_level,
                        std::optional<DeviceAddress::Type> address_type,
                        AdvertisingStatusCallback status_callback);

  void set_slow_advertising_interval(uint32_t min, uint32_t max);
  void set_fast_advertising_interval(uint32_t min, uint32_t max);
  void set_very_fast_advertising_interval(uint32_t min, uint32_t max);

  void set_slow_adv_max_tx_power(int8_t power);
  void set_fast_adv_max_tx_power(int8_t power);
  void set_very_fast_adv_max_tx_power(int8_t power);

  // Registers a callback invoked once whenever an active advertisement stops
  // (either explicitly via AdvertisementInstance destruction or due to an
  // incoming connection). Not invoked when LowEnergyAdvertisingManager is
  // destroyed. The callback must not destroy LowEnergyAdvertisingManager or
  // replace this callback reentrantly while invoked.
  void set_on_advertising_stopped_callback(pw::Function<void()> callback) {
    on_advertising_stopped_cb_ = std::move(callback);
  }

 private:
  struct ActiveAdvertisement {
    AdvertisementId id;
    pw::chrono::SystemClock::time_point start_time;
    AdvertisingInterval interval;
    hci::LowEnergyAdvertiser::AdvertisingOptions options;
    bool connectable;
    DeviceAddress::Type address_type;
    inspect::Node inspect_node;

    void AttachInspect(inspect::Node& parent);
  };

  // Removes |id| from |active_advertisements_| and updates Inspect state.
  // Returns true if |id| was present.
  bool RemoveActiveAdvertisement(AdvertisementId id);

  // Used to communicate with the controller. |advertiser_| must outlive this
  // advertising manager.
  hci::LowEnergyAdvertiser* advertiser_;  // weak

  // Used to obtain the local device address for advertising. Must outlive this
  // advertising manager.
  hci::LocalAddressDelegate* local_addr_delegate_;  // weak

  pw::async::Dispatcher& dispatcher_;

  // Inspect state. |inspect_node_| and |advertisements_node_| must be declared
  // before |active_advertisements_| so child nodes are destroyed before their
  // parent nodes.
  inspect::Node inspect_node_;
  // Derived from |!active_advertisements_.empty()| (GAP's active
  // advertisements), whereas |advertising()| queries the HCI advertiser's
  // |IsAdvertising()|.
  BoolInspectable<bool> advertising_{false};
  UintMetricCounter failed_count_;
  inspect::Node advertisements_node_;

  std::unordered_map<AdvertisementId, ActiveAdvertisement>
      active_advertisements_;

  hci::AdvertisingIntervalRange slow_interval_ = {
      kLEAdvertisingSlowIntervalMin, kLEAdvertisingSlowIntervalMax};
  hci::AdvertisingIntervalRange fast_interval_ = {
      kLEAdvertisingFastIntervalMin2, kLEAdvertisingFastIntervalMax2};
  hci::AdvertisingIntervalRange very_fast_interval_ = {
      kLEAdvertisingFastIntervalMin1, kLEAdvertisingFastIntervalMax1};

  int8_t slow_adv_max_tx_power_ =
      hci_spec::kLEExtendedAdvertisingTxPowerNoPreference;
  int8_t fast_adv_max_tx_power_ =
      hci_spec::kLEExtendedAdvertisingTxPowerNoPreference;
  int8_t very_fast_adv_max_tx_power_ =
      hci_spec::kLEExtendedAdvertisingTxPowerNoPreference;

  pw::Function<void()> on_advertising_stopped_cb_;

  // Note: Should remain the last member so it'll be destroyed and
  // invalidate it's pointers before other members are destroyed.
  WeakSelf<LowEnergyAdvertisingManager> weak_self_;

  BT_DISALLOW_COPY_AND_ASSIGN_ALLOW_MOVE(LowEnergyAdvertisingManager);
};

}  // namespace gap
}  // namespace bt
