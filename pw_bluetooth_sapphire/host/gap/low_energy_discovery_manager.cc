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

#include "pw_bluetooth_sapphire/internal/host/gap/low_energy_discovery_manager.h"

#include <lib/fit/function.h>
#include <pw_assert/check.h>

#include <algorithm>
#include <vector>

#include "pw_bluetooth_sapphire/internal/host/gap/peer.h"
#include "pw_bluetooth_sapphire/internal/host/gap/peer_cache.h"
#include "pw_bluetooth_sapphire/internal/host/hci/advertising_packet_filter.h"
#include "pw_bluetooth_sapphire/internal/host/hci/discovery_filter.h"
#include "pw_bluetooth_sapphire/internal/host/hci/low_energy_scanner.h"

namespace bt::gap {

constexpr uint16_t kLEPassiveScanInterval = kLEScanSlowInterval1;
constexpr uint16_t kLEPassiveScanWindow = kLEScanSlowWindow1;

const char* kInspectPausedCountPropertyName = "paused";
const char* kInspectStatePropertyName = "state";
const char* kInspectFailedCountPropertyName = "failed_count";
const char* kInspectScanIntervalPropertyName = "active_scan_interval_ms";
const char* kInspectScanWindowPropertyName = "active_scan_window_ms";

LowEnergyDiscoverySession::LowEnergyDiscoverySession(
    uint16_t scan_id,
    bool active,
    pw::async::Dispatcher& dispatcher,
    fit::function<void(LowEnergyDiscoverySession*)> notify_cached_peers_cb,
    fit::function<void(LowEnergyDiscoverySession*)> on_stop_cb)
    : WeakSelf(this),
      scan_id_(scan_id),
      active_(active),
      heap_dispatcher_(dispatcher),
      notify_cached_peers_cb_(std::move(notify_cached_peers_cb)),
      on_stop_cb_(std::move(on_stop_cb)) {}

LowEnergyDiscoverySession::~LowEnergyDiscoverySession() {
  if (alive_ && on_stop_cb_) {
    on_stop_cb_(this);
  }
}

void LowEnergyDiscoverySession::SetResultCallback(PeerFoundFunction callback) {
  if (!alive_) {
    return;
  }

  peer_found_fn_ = std::move(callback);

  // We post the call on the dispatcher to avoid client bugs (e.g. deadlock)
  // when peer_found_fn_ is called in SetResultCallback().
  pw::Status post_status = heap_dispatcher_.Post(
      [self = GetWeakPtr()](pw::async::Context, pw::Status status) {
        if (!status.ok() || !self.is_alive()) {
          return;
        }
        self->notify_cached_peers_cb_(&self.get());
      });
  PW_DCHECK(post_status.ok());
}

void LowEnergyDiscoverySession::NotifyDiscoveryResult(const Peer& peer) const {
  if (!alive_ || !peer_found_fn_) {
    return;
  }

  peer_found_fn_(peer);
}

void LowEnergyDiscoverySession::NotifyError() {
  alive_ = false;
  if (error_cb_) {
    error_cb_();
  }
}

void LowEnergyDiscoverySession::Stop() {
  PW_DCHECK(alive_);
  on_stop_cb_(this);
  alive_ = false;
}

LowEnergyDiscoveryManager::LowEnergyDiscoveryManager(
    hci::LowEnergyScanner* scanner,
    PeerCache* peer_cache,
    const hci::AdvertisingPacketFilter::Config& packet_filter_config,
    pw::async::Dispatcher& dispatcher)
    : WeakSelf(this),
      dispatcher_(dispatcher),
      state_(State::kIdle, StateToString),
      peer_cache_(peer_cache),
      packet_filter_config_(packet_filter_config),
      paused_count_(0),
      scanner_(scanner) {
  PW_CHECK(peer_cache_);
  PW_CHECK(scanner_);

  scanner_->set_delegate(this);
}

LowEnergyDiscoveryManager::~LowEnergyDiscoveryManager() {
  scanner_->set_delegate(nullptr);

  DeactivateAndNotifySessions();
}

void LowEnergyDiscoveryManager::StartDiscovery(
    bool active,
    std::vector<hci::DiscoveryFilter> discovery_filters,
    SessionCallback callback) {
  bt_log(INFO, "gap-le", "start %s discovery", active ? "active" : "passive");

  // A new discovery request can immediately attach to an existing scan run if:
  //
  //    1. There are no requests queued in pending_ waiting to start a scan.
  //    2. Active discovery sessions exist (sessions_ is not empty).
  //
  // Note: If sessions_ is not empty while stopping, scanning was only
  // transiently stopped (e.g. to reload filters or switch scan periods), so we
  // can attach the session now and it will be included when scanning resumes.
  if (pending_.empty() && !sessions_.empty()) {
    // If this is the first active session (upgrading an ongoing passive scan to
    // an active scan), stop scanning so OnScanStatus() can restart in active
    // mode.
    if (active && std::none_of(sessions_.begin(), sessions_.end(), [](auto& s) {
          return s.second->active();
        })) {
      StopScan();
    }

    auto session = AddSession(next_scan_id_++, active, discovery_filters);

    // Post the callback instead of calling it synchronously to avoid bugs
    // caused by client code not expecting this.
    (void)heap_dispatcher_.Post(
        [cb = std::move(callback), discovery_session = std::move(session)](
            pw::async::Context /*ctx*/, pw::Status status) mutable {
          if (status.ok()) {
            cb(std::move(discovery_session));
          }
        });

    // If we have already offloaded packet filters to the Controller, the
    // Controller will only return peers matching the filters it is configured
    // with. Those filters may not be a strict subset of the newly added scan
    // session. The new scan session may miss out on previously seen, but
    // discarded, valid peers. As such, if a scan session is joining during an
    // ongoing scan, we need to stop the scan, update Controller filters (done
    // in AddSession(...) above), and then restart the scan (via
    // OnScanStatus() later).
    if (scanner_->IsUsingOffloadedFiltering() ||
        scanner_->WantsOffloadedFiltering()) {
      bt_log(INFO,
             "gap-le",
             "offloaded filtering enabled, adding new scan session requires "
             "reloading all filters in the Controller");
      StopScan();
    }

    return;
  }

  // Otherwise, queue this request in pending_. This applies when:
  // - There are no active sessions (sessions_ is empty), so a new scan must be
  //   started.
  // - Prior requests are already queued in pending_, so this request must wait
  //   its turn.
  pending_.push_back({.scan_id = next_scan_id_++,
                      .active = active,
                      .filters = std::move(discovery_filters),
                      .callback = std::move(callback)});

  if (paused()) {
    return;
  }

  // If both the discovery manager and underlying scanner are idle, initiate
  // scanning immediately. Otherwise (if starting or stopping), scanning will
  // be initiated once the state transition completes.
  if (state_.value() == State::kIdle && scanner_->IsIdle()) {
    StartScan(active);
  }
}

LowEnergyDiscoveryManager::PauseToken
LowEnergyDiscoveryManager::PauseDiscovery() {
  paused_count_.Set(*paused_count_ + 1);
  if (*paused_count_ == 1) {
    bt_log(TRACE, "gap-le", "Pausing discovery");
    StopScan();
  }

  return PauseToken([this, self = GetWeakPtr()]() {
    if (!self.is_alive()) {
      return;
    }

    PW_DCHECK(paused());
    paused_count_.Set(*paused_count_ - 1);
    if (*paused_count_ == 0) {
      ResumeDiscovery();
    }
  });
}

bool LowEnergyDiscoveryManager::discovering() const {
  return std::any_of(sessions_.begin(), sessions_.end(), [](auto& s) {
    return s.second->active();
  });
}

void LowEnergyDiscoveryManager::AttachInspect(inspect::Node& parent,
                                              std::string name) {
  inspect_.node = parent.CreateChild(name);
  paused_count_.AttachInspect(inspect_.node, kInspectPausedCountPropertyName);
  state_.AttachInspect(inspect_.node, kInspectStatePropertyName);
  inspect_.failed_count =
      inspect_.node.CreateUint(kInspectFailedCountPropertyName, 0);
  inspect_.active_scan_interval_ms =
      inspect_.node.CreateDouble(kInspectScanIntervalPropertyName, 0);
  inspect_.active_scan_window_ms =
      inspect_.node.CreateDouble(kInspectScanWindowPropertyName, 0);
}

void LowEnergyDiscoveryManager::set_active_scan_parameters(uint16_t interval,
                                                           uint16_t window) {
  if (interval == 0 && window == 0) {
    bt_log(INFO,
           "gap-le",
           "ignoring request: both active scan interval and window are 0, "
           "using current values: (interval: %#.4x, window: %#.4x)",
           active_scan_interval_,
           active_scan_window_);
    return;
  }

  uint16_t new_interval = interval == 0 ? active_scan_interval_ : interval;
  uint16_t new_window = window == 0 ? active_scan_window_ : window;

  uint16_t interval_min = hci_spec::kLEScanIntervalMin;
  uint16_t interval_max = hci_spec::kLEScanIntervalMax;
  uint16_t window_min = hci_spec::kLEScanWindowMin;
  uint16_t window_max = hci_spec::kLEScanWindowMax;

  if (scanner_->IsExtendedScanner()) {
    interval_min = hci_spec::kLEExtendedScanIntervalMin;
    interval_max = hci_spec::kLEExtendedScanIntervalMax;
    window_min = hci_spec::kLEExtendedScanWindowMin;
    window_max = hci_spec::kLEExtendedScanWindowMax;
  }

  if (new_interval < interval_min || new_interval > interval_max) {
    bt_log(WARN,
           "gap-le",
           "ignoring request: active scan interval out of range: %#.4x "
           "(range: [%#.4x, %#.4x]) (current: %#.4x)",
           new_interval,
           interval_min,
           interval_max,
           active_scan_interval_);
    return;
  }

  if (new_window < window_min || new_window > window_max) {
    bt_log(WARN,
           "gap-le",
           "ignoring request: active scan window out of range: %#.4x "
           "(range: [%#.4x, %#.4x]) (current: %#.4x)",
           new_window,
           window_min,
           window_max,
           active_scan_window_);
    return;
  }

  if (new_window > new_interval) {
    bt_log(WARN,
           "gap-le",
           "ignoring request: active scan window (%#.4x) must be <= interval "
           "(%#.4x), continuing to use current values (interval: %#.4x, "
           "window: %#.4x)",
           new_window,
           new_interval,
           active_scan_interval_,
           active_scan_window_);
    return;
  }

  bt_log(INFO,
         "gap-le",
         "setting active scan parameters to interval %#.4x, window %#.4x "
         "(previous interval: %#.4x, window: %#.4x)",
         new_interval,
         new_window,
         active_scan_interval_,
         active_scan_window_);

  active_scan_interval_ = new_interval;
  active_scan_window_ = new_window;
}

std::string LowEnergyDiscoveryManager::StateToString(State state) {
  switch (state) {
    case State::kIdle:
      return "Idle";
    case State::kStarting:
      return "Starting";
    case State::kActive:
      return "Active";
    case State::kPassive:
      return "Passive";
    case State::kStopping:
      return "Stopping";
  }
}

std::unique_ptr<LowEnergyDiscoverySession>
LowEnergyDiscoveryManager::AddSession(
    uint16_t scan_id,
    bool active,
    const std::vector<hci::DiscoveryFilter>& discovery_filters) {
  auto on_stop_cb = [this](LowEnergyDiscoverySession* session) {
    RemoveSession(session);
  };

  auto notify_cached_peers_cb = [this](LowEnergyDiscoverySession* session) {
    scanner_->NotifyCachedPeers(session->scan_id());
  };

  auto session = std::make_unique<LowEnergyDiscoverySession>(
      scan_id,
      active,
      dispatcher_,
      std::move(notify_cached_peers_cb),
      std::move(on_stop_cb));

  sessions_[scan_id] = session.get();
  scanner_->SetPacketFilters(session->scan_id(), discovery_filters);
  return session;
}

void LowEnergyDiscoveryManager::RemoveSession(
    LowEnergyDiscoverySession* session) {
  // Only alive sessions are allowed to call this method. If there is at
  // least one alive session object out there, then we MUST be scanning.
  PW_DCHECK(session->alive());

  scanner_->UnsetPacketFilters(session->scan_id());
  sessions_.erase(session->scan_id());

  bool last_active = session->active() &&
                     std::none_of(sessions_.begin(),
                                  sessions_.end(),
                                  [](auto& s) { return s.second->active(); });

  // Stop scanning if the session count has dropped to zero or the scan type
  // needs to be downgraded to passive. If offloaded filtering is enabled or can
  // now be enabled because filter memory was freed, stop scanning so offloaded
  // filters are updated when scanning is stopped.
  if (sessions_.empty() || last_active ||
      scanner_->IsUsingOffloadedFiltering() ||
      scanner_->WantsOffloadedFiltering()) {
    bt_log(TRACE,
           "gap-le",
           "Last %sdiscovery session removed (or reconfiguring offloaded "
           "filters), stopping scan (sessions: %zu)",
           last_active ? "active " : "",
           sessions_.size());
    StopScan();
    return;
  }
}

void LowEnergyDiscoveryManager::OnPeerFound(
    const std::unordered_set<uint16_t>& scan_ids,
    const hci::LowEnergyScanResult& result) {
  auto self = GetWeakPtr();
  auto peer = peer_cache_->FindByAddress(result.address());
  Peer::WeakPtr weak_peer = peer ? peer->GetWeakPtr() : Peer::WeakPtr();

  if (peer && peer->connectable() && peer->le() && connectable_cb_) {
    bt_log(TRACE,
           "gap-le",
           "found connectable peer (id: %s)",
           bt_str(peer->identifier()));
    connectable_cb_(peer, ConnectableAdvertisementType::kUndirected);
    if (!self.is_alive()) {
      return;
    }
    peer = weak_peer.is_alive() ? &weak_peer.get() : nullptr;
  }

  // Don't notify sessions of unknown LE peers during passive scan.
  if (scanner_->IsPassiveScanning() && (!peer || !peer->le())) {
    return;
  }

  // Create a new entry if we found the device during general discovery.
  if (!peer) {
    peer = peer_cache_->NewPeer(result.address(), result.connectable());
    if (!self.is_alive() || !peer) {
      return;
    }
    weak_peer = peer->GetWeakPtr();
  } else if (!peer->connectable() && result.connectable()) {
    bt_log(DEBUG,
           "gap-le",
           "received connectable advertisement from previously "
           "non-connectable "
           "peer (address: %s, "
           "peer: %s)",
           bt_str(result.address()),
           bt_str(peer->identifier()));
    peer->set_connectable(true);
    if (!self.is_alive() || !weak_peer.is_alive()) {
      return;
    }
  }

  peer->MutLe().SetAdvertisingData(result.rssi(),
                                   result.data(),
                                   dispatcher_.now(),
                                   result.advertising_sid(),
                                   result.periodic_advertising_interval());
  if (!self.is_alive() || !weak_peer.is_alive()) {
    return;
  }

  for (uint16_t scan_id : scan_ids) {
    if (!self.is_alive() || !weak_peer.is_alive()) {
      return;
    }
    if (auto iter = sessions_.find(scan_id); iter != sessions_.end()) {
      iter->second->NotifyDiscoveryResult(*peer);
    }
  }
}

void LowEnergyDiscoveryManager::OnDirectedAdvertisement(
    const hci::LowEnergyScanResult& result) {
  bt_log(TRACE,
         "gap-le",
         "Received directed advertisement (address: %s, %s)",
         result.address().ToString().c_str(),
         (result.resolved() ? "resolved" : "not resolved"));

  auto peer = peer_cache_->FindByAddress(result.address());
  if (!peer) {
    bt_log(DEBUG,
           "gap-le",
           "ignoring connection request from unknown peripheral: %s",
           result.address().ToString().c_str());
    return;
  }

  if (!peer->le()) {
    bt_log(DEBUG,
           "gap-le",
           "rejecting connection request from non-LE peripheral: %s",
           result.address().ToString().c_str());
    return;
  }

  auto self = GetWeakPtr();
  Peer::WeakPtr weak_peer = peer->GetWeakPtr();
  if (peer->connectable() && connectable_cb_) {
    connectable_cb_(peer, ConnectableAdvertisementType::kDirected);
    if (!self.is_alive() || !weak_peer.is_alive()) {
      return;
    }
  }

  // Snapshot passive scan IDs before invoking callbacks because a callback may
  // stop another session or start a new session (triggering a rehash).
  std::vector<uint16_t> passive_scan_ids;
  passive_scan_ids.reserve(sessions_.size());
  for (const auto& [scan_id, session] : sessions_) {
    if (!session->active()) {
      passive_scan_ids.push_back(scan_id);
    }
  }

  for (uint16_t scan_id : passive_scan_ids) {
    if (!self.is_alive() || !weak_peer.is_alive()) {
      return;
    }
    if (auto iter = sessions_.find(scan_id); iter != sessions_.end()) {
      iter->second->NotifyDiscoveryResult(*peer);
    }
  }
}

void LowEnergyDiscoveryManager::OnScanStatus(
    hci::LowEnergyScanner::ScanStatus status) {
  switch (status) {
    case hci::LowEnergyScanner::ScanStatus::kFailed:
      OnScanFailed();
      return;
    case hci::LowEnergyScanner::ScanStatus::kPassive:
      OnPassiveScanStarted();
      return;
    case hci::LowEnergyScanner::ScanStatus::kActive:
      OnActiveScanStarted();
      return;
    case hci::LowEnergyScanner::ScanStatus::kStopped:
      OnScanStopped();
      return;
    case hci::LowEnergyScanner::ScanStatus::kComplete:
      OnScanComplete();
      return;
  }
}

void LowEnergyDiscoveryManager::OnScanFailed() {
  bt_log(ERROR, "gap-le", "failed to initiate scan!");

  inspect_.failed_count.Add(1);

  // Report failure on all currently pending requests. If any of the
  // callbacks issue a retry the new requests will get re-queued and
  // notified of failure in the same loop here.
  while (!pending_.empty()) {
    auto request = std::move(pending_.back());
    pending_.pop_back();
    scanner_->UnsetPacketFilters(request.scan_id);
    request.callback(nullptr);
  }

  DeactivateAndNotifySessions();
}

void LowEnergyDiscoveryManager::OnPassiveScanStarted() {
  bt_log(TRACE, "gap-le", "passive scan started");

  state_.Set(State::kPassive);

  // Stop the passive scan if an active scan was requested while the scan
  // was starting. The active scan will start in OnScanStopped() once the
  // passive scan stops.
  if (std::any_of(sessions_.begin(),
                  sessions_.end(),
                  [](auto& s) { return s.second->active(); }) ||
      std::any_of(
          pending_.begin(), pending_.end(), [](auto& p) { return p.active; })) {
    bt_log(TRACE,
           "gap-le",
           "active scan requested while passive scan was starting");
    StopScan();
    return;
  }

  NotifyPending();
}

void LowEnergyDiscoveryManager::OnActiveScanStarted() {
  bt_log(TRACE, "gap-le", "active scan started");
  state_.Set(State::kActive);
  NotifyPending();
}

void LowEnergyDiscoveryManager::OnScanStopped() {
  bt_log(DEBUG,
         "gap-le",
         "stopped scanning (paused: %d, pending: %zu, sessions: %zu)",
         paused(),
         pending_.size(),
         sessions_.size());

  if (!MaybeRestartScanning()) {
    CompleteScanStop();
  }
}

void LowEnergyDiscoveryManager::OnScanComplete() {
  bt_log(TRACE, "gap-le", "end of scan period");

  state_.Set(State::kIdle);

  if (paused()) {
    return;
  }

  // If |sessions_| is empty this is because sessions were stopped while the
  // scanner was shutting down after the end of the scan period. Restart the
  // scan as long as clients are waiting for it.
  ResumeDiscovery();
}

void LowEnergyDiscoveryManager::NotifyPending() {
  // Create and register all sessions before notifying the clients. We do
  // this so that the reference count is incremented for all new sessions
  // before the callbacks execute, to prevent a potential case in which a
  // callback stops its session immediately which could cause the reference
  // count to drop the zero before all clients receive their session object.
  if (pending_.empty()) {
    return;
  }

  // Drain pending_ into a local vector before invoking client callbacks so
  // re-entrant StartDiscovery() calls do not mutate the batch being notified.
  std::vector<DiscoveryRequest> pending = std::move(pending_);
  pending_.clear();

  bool has_unregistered_filters = false;
  std::vector<std::unique_ptr<LowEnergyDiscoverySession>> new_sessions;
  new_sessions.reserve(pending.size());
  for (DiscoveryRequest& req : pending) {
    has_unregistered_filters |= !req.filters_registered;
    new_sessions.push_back(AddSession(req.scan_id, req.active, req.filters));
  }

  auto self = GetWeakPtr();
  for (size_t i = pending.size(); i > 0; i--) {
    auto cb = std::move(pending[i - 1].callback);
    cb(std::move(new_sessions[i - 1]));
    if (!self.is_alive()) {
      return;
    }
  }

  if (has_unregistered_filters && !sessions_.empty() &&
      (scanner_->IsUsingOffloadedFiltering() ||
       scanner_->WantsOffloadedFiltering())) {
    bt_log(INFO,
           "gap-le",
           "offloaded filtering enabled, pending scan session added during "
           "scan startup requires reloading filters");
    StopScan();
  }
}

void LowEnergyDiscoveryManager::StartScan(bool active) {
  auto cb = [self = GetWeakPtr()](auto status) {
    if (self.is_alive()) {
      self->OnScanStatus(status);
    }
  };

  // TODO(armansito): A client that is interested in scanning nearby beacons
  // and calculating proximity based on RSSI changes may want to disable
  // duplicate filtering. We generally shouldn't allow this unless a client
  // has the capability for it. Processing all HCI events containing
  // advertising reports will both generate a lot of bus traffic and
  // performing duplicate filtering on the host will take away CPU cycles
  // from other things. It's a valid use case but needs proper management.
  // For now we always make the controller filter duplicate reports.
  hci::LowEnergyScanner::ScanOptions options{
      .active = active,
      .filter_duplicates = true,
      .filter_policy =
          pw::bluetooth::emboss::LEScanFilterPolicy::BASIC_UNFILTERED,
      .period = scan_period_,
      .scan_response_timeout = kLEScanResponseTimeout,
  };

  // See Core Spec v7.0, Vol 3, Part C, Section 9.3.11 "Connection
  // Establishment Timing Parameters".
  if (active) {
    options.interval = active_scan_interval_;
    options.window = active_scan_window_;
  } else {
    options.interval = kLEPassiveScanInterval;
    options.window = kLEPassiveScanWindow;
    // TODO(armansito): Use the controller filter accept policy to filter
    // advertisements.
  }

  // Since we use duplicate filtering, we stop and start the scan
  // periodically to re-process advertisements. We use the minimum required
  // scan period for general discovery (by default; |scan_period_| can be
  // modified, e.g. by unit tests).
  state_.Set(State::kStarting);
  for (DiscoveryRequest& req : pending_) {
    scanner_->SetPacketFilters(req.scan_id, req.filters);
    req.filters_registered = true;
  }
  scanner_->ApplyPacketFilters([self = GetWeakPtr(),
                                options,
                                status_cb =
                                    std::move(cb)](auto result) mutable {
    if (!self.is_alive()) {
      return;
    }

    if (result == ToResult(HostError::kCanceled)) {
      return;
    }

    if (result.is_error()) {
      bt_log(
          WARN, "gap-le", "failed to apply packet filters: %s", bt_str(result));
      self->state_.Set(State::kIdle);
      self->OnScanFailed();
      return;
    }

    if (self->state_.value() != State::kStarting) {
      return;
    }

    if (self->paused()) {
      self->state_.Set(State::kIdle);
      return;
    }

    self->scanner_->StartScan(options, std::move(status_cb));
  });

  inspect_.active_scan_interval_ms.Set(HciScanIntervalToMs(options.interval));
  inspect_.active_scan_window_ms.Set(HciScanWindowToMs(options.window));
}

void LowEnergyDiscoveryManager::StopScan() {
  if (state_.value() == State::kStopping) {
    return;
  }
  state_.Set(State::kStopping);
  if (scanner_->StopScan() ||
      scanner_->state() == hci::LowEnergyScanner::State::kStopping) {
    return;
  }

  CompleteScanStop();
}

void LowEnergyDiscoveryManager::CompleteScanStop() {
  if (MaybeRestartScanning()) {
    return;
  }

  // When scanning stops while packet filters remain registered (for example,
  // when StopScan() completes during parameter reconfiguration or when active
  // discovery sessions still exist), those filters must be preserved for when
  // scanning resumes. Transitioning to State::kIdle without clearing filters
  // allows scanning to cleanly restart with existing session filters intact.
  if (scanner_->HasRegisteredFilters()) {
    state_.Set(State::kIdle);
    return;
  }

  // Remain in State::kStopping while asynchronous hardware filter clearing
  // executes so any discovery requests arriving during cleanup are safely
  // queued in pending_.
  scanner_->ClearPacketFilters([self = GetWeakPtr()](auto /*result*/) {
    if (!self.is_alive()) {
      return;
    }

    if (!self->MaybeRestartScanning()) {
      self->state_.Set(State::kIdle);
    }
  });
}

bool LowEnergyDiscoveryManager::MaybeRestartScanning() {
  bool active = false;
  bool should_restart = false;

  // Existing Sessions (!sessions_.empty()): Scanning was transiently stopped
  // to commit updated offloaded packet filters to Controller hardware
  // (Stop-Apply-Start), to toggle between passive and active scan modes, or
  // to restart scanning after periodic timer expiration (ResumeDiscovery).
  if (!sessions_.empty()) {
    active |= std::any_of(sessions_.begin(), sessions_.end(), [](auto& s) {
      return s.second->active();
    });
    should_restart = true;
  }

  // Pending Requests (!pending_.empty()): New discovery requests arrived while
  // the scanner was in a transitioning state (kStarting or kStopping, such as
  // awaiting asynchronous hardware filter clearing). Now that scanning has
  // stopped, scanning must be initiated to serve these queued clients.
  if (!pending_.empty()) {
    active |= std::any_of(
        pending_.begin(), pending_.end(), [](auto& p) { return p.active; });
    should_restart = true;
  }

  if (!should_restart) {
    return false;
  }

  // If discovery is currently paused, hardware scanning must remain disabled.
  // We transition to kIdle and leave session registrations intact in memory so
  // scanning resumes seamlessly upon unpausing via ResumeDiscovery().
  if (paused()) {
    state_.Set(State::kIdle);
    return true;
  }

  bt_log(DEBUG,
         "gap-le",
         "initiating scanning for existing sessions or pending requests");
  StartScan(active);
  return true;
}

void LowEnergyDiscoveryManager::ResumeDiscovery() {
  PW_DCHECK(!paused());

  if (!scanner_->IsIdle()) {
    bt_log(TRACE, "gap-le", "attempt to resume discovery when it is not idle");
    return;
  }

  MaybeRestartScanning();
}

void LowEnergyDiscoveryManager::DeactivateAndNotifySessions() {
  // If there are any active sessions we invalidate by notifying of an
  // error.

  // We move the initial set and notify those, if any error callbacks create
  // additional sessions they will be added to pending_
  auto sessions = std::move(sessions_);
  for (const auto& [_, session] : sessions) {
    if (session->alive()) {
      session->NotifyError();
    }
  }

  scanner_->ClearPacketFilters([self = GetWeakPtr()](auto /*result*/) {
    if (!self.is_alive()) {
      return;
    }

    if (!self->MaybeRestartScanning()) {
      self->state_.Set(State::kIdle);
    }
  });
}

}  // namespace bt::gap
