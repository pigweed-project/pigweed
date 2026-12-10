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

#include "pw_bluetooth_sapphire/internal/host/gap/low_energy_connection.h"

#include <pw_assert/check.h>

#include "pw_bluetooth_sapphire/internal/host/common/error.h"
#include "pw_bluetooth_sapphire/internal/host/common/host_error.h"
#include "pw_bluetooth_sapphire/internal/host/gap/low_energy_connection_manager.h"
#include "pw_bluetooth_sapphire/internal/host/sm/security_manager.h"

namespace bt::gap::internal {

namespace {

constexpr const char* kInspectPeerIdPropertyName = "peer_id";
constexpr const char* kInspectPeerAddressPropertyName = "peer_address";
constexpr const char* kInspectRefsPropertyName = "ref_count";
constexpr const char* kInspectConnectionCompletedTimePropertyName = "@time";

// Connection parameters to use when the peer's preferred connection parameters
// are not known.
constexpr hci_spec::LEPreferredConnectionParameters
    kDefaultPreferredConnectionParameters(
        hci_spec::defaults::kLEConnectionIntervalMin,
        hci_spec::defaults::kLEConnectionIntervalMax,
        /*max_latency=*/0,
        hci_spec::defaults::kLESupervisionTimeout);
static_assert(kDefaultPreferredConnectionParameters.IsValid());

}  // namespace

std::unique_ptr<LowEnergyConnection> LowEnergyConnection::Create(
    Peer::WeakPtr peer,
    std::unique_ptr<hci::LowEnergyConnection> link,
    LowEnergyConnectionOptions connection_options,
    PeerDisconnectCallback peer_disconnect_cb,
    ErrorCallback error_cb,
    WeakSelf<LowEnergyConnectionManager>::WeakPtr conn_mgr,
    l2cap::ChannelManager* l2cap,
    gatt::GATT::WeakPtr gatt,
    hci::Transport::WeakPtr hci,
    pw::bluetooth_sapphire::LeaseProvider& wake_lease_provider,
    pw::async::Dispatcher& dispatcher,
    const LowEnergyState& low_energy_state) {
  // Catch any errors/disconnects during connection initialization so that they
  // are reported by returning a nullptr. This is less error-prone than calling
  // the user's callbacks during initialization.
  bool error = false;
  auto peer_disconnect_cb_temp = [&error](auto) { error = true; };
  auto error_cb_temp = [&error] { error = true; };

  std::unique_ptr<LowEnergyConnection> connection(
      new LowEnergyConnection(std::move(peer),
                              std::move(link),
                              connection_options,
                              std::move(peer_disconnect_cb_temp),
                              std::move(error_cb_temp),
                              std::move(conn_mgr),
                              l2cap,
                              std::move(gatt),
                              std::move(hci),
                              dispatcher,
                              low_energy_state,
                              wake_lease_provider));

  // This looks strange, but it is possible for InitializeFixedChannels() to
  // trigger an error and still return true, so |error| can change between the
  // first and last check.
  if (error || !connection->InitializeFixedChannels() || error) {
    return nullptr;
  }

  // Now it is safe to set the user's callbacks, as no more errors/disconnects
  // can be signaled before returning.
  connection->set_peer_disconnect_callback(std::move(peer_disconnect_cb));
  connection->set_error_callback(std::move(error_cb));
  return connection;
}

LowEnergyConnection::LowEnergyConnection(
    Peer::WeakPtr peer,
    std::unique_ptr<hci::LowEnergyConnection> link,
    LowEnergyConnectionOptions connection_options,
    PeerDisconnectCallback peer_disconnect_cb,
    ErrorCallback error_cb,
    WeakSelf<LowEnergyConnectionManager>::WeakPtr conn_mgr,
    l2cap::ChannelManager* l2cap,
    gatt::GATT::WeakPtr gatt,
    hci::Transport::WeakPtr hci,
    pw::async::Dispatcher& dispatcher,
    const LowEnergyState& low_energy_state,
    pw::bluetooth_sapphire::LeaseProvider& wake_lease_provider)
    : dispatcher_(dispatcher),
      peer_(std::move(peer)),
      link_(std::move(link)),
      connection_options_(connection_options),
      conn_mgr_(std::move(conn_mgr)),
      l2cap_(l2cap),
      gatt_(std::move(gatt)),
      hci_(std::move(hci)),
      peer_disconnect_callback_(std::move(peer_disconnect_cb)),
      error_callback_(std::move(error_cb)),
      create_time_(dispatcher.now()),
      local_supports_ll_conn_param_req_(low_energy_state.IsFeatureSupported(
          hci_spec::LESupportedFeature::kConnectionParametersRequestProcedure)),
      refs_(/*convert=*/[](const auto& refs) {
        return static_cast<int64_t>(refs.size());
      }),
      weak_self_(this),
      weak_self_for_refs_(this),
      weak_delegate_(this) {
  PW_CHECK(peer_.is_alive());
  PW_CHECK(link_);
  PW_CHECK(conn_mgr_.is_alive());
  PW_CHECK(gatt_.is_alive());
  PW_CHECK(hci_.is_alive());
  PW_CHECK(peer_disconnect_callback_);
  PW_CHECK(error_callback_);
  cmd_ = hci_->command_channel()->GetWeakPtr();
  PW_CHECK(cmd_.is_alive());

  // Only create an IsoStreamManager if the controller supports Isochronous
  // streams.
  if (low_energy_state.IsConnectedIsochronousStreamSupported()) {
    iso_mgr_ = iso::IsoStreamManager::CreatePeripheral(
        link_->handle(), hci_->GetWeakPtr(), dispatcher_, wake_lease_provider);
  }

  link_->set_peer_disconnect_callback(
      [this](const auto&, auto reason) { peer_disconnect_callback_(reason); });

  RegisterEventHandlers();
  StartConnectionPauseTimeout();
}

LowEnergyConnection::~LowEnergyConnection() {
  weak_self_.InvalidatePtrs();

  cmd_->RemoveEventHandler(conn_update_cmpl_handler_id_);
  cmd_->RemoveEventHandler(remote_conn_param_req_handler_id_);

  // Unregister this link from the GATT profile and the L2CAP plane. This
  // invalidates all L2CAP channels that are associated with this link.
  gatt_->RemoveConnection(peer_id());
  l2cap_->RemoveConnection(link_->handle());

  // Invalidate |weak_delegate_| after removing the L2CAP connection so that
  // closing the SMP fixed channel can still notify the pairing delegate of
  // pairing failure via OnPairingComplete().
  weak_delegate_.InvalidatePtrs();

  // Notify all active references that the link is gone. This will
  // synchronously notify all refs.
  CloseRefs();

  // All handles are now inactive and can no longer call back into this
  // connection.
  weak_self_for_refs_.InvalidatePtrs();
}

std::unique_ptr<bt::gap::LowEnergyConnectionHandle>
LowEnergyConnection::AddRef() {
  auto self = GetWeakPtr();
  auto self_for_refs = weak_self_for_refs_.GetWeakPtr();
  auto release_cb = [self, self_for_refs](LowEnergyConnectionHandle* handle) {
    if (self.is_alive()) {
      self->conn_mgr_->ReleaseReference(handle);
      return;
    }
    // |self| is invalidated at the start of ~LowEnergyConnection, after this
    // connection has been removed from |conn_mgr_|. If |self_for_refs| is still
    // alive, a closed callback run by CloseRefs() released a sibling handle.
    // Drop it so that CloseRefs() does not visit it after it is freed.
    if (self_for_refs.is_alive()) {
      self_for_refs->DropRef(handle);
    }
  };
  auto accept_cis_cb = [self](iso::CigCisIdentifier id,
                              iso::CisEstablishedCallback cb) {
    PW_CHECK(self.is_alive());
    return self->AcceptCis(id, std::move(cb));
  };
  auto bondable_cb = [self] {
    PW_CHECK(self.is_alive());
    return self->bondable_mode();
  };
  auto security_cb = [self] {
    PW_CHECK(self.is_alive());
    return self->security();
  };
  auto role_cb = [self] {
    PW_CHECK(self.is_alive());
    return self->role();
  };
  std::unique_ptr<bt::gap::LowEnergyConnectionHandle> conn_ref(
      new LowEnergyConnectionHandle(
          peer_id(),
          handle(),
          std::move(release_cb),
          std::move(accept_cis_cb),
          std::move(bondable_cb),
          std::move(security_cb),
          std::move(role_cb),
          conn_mgr_->transfer_periodic_advertising_sync_fn_.share()));
  PW_CHECK(conn_ref);

  refs_.Mutable()->insert(conn_ref.get());

  bt_log(DEBUG,
         "gap-le",
         "added ref (peer: %s, handle %#.4x, count: %zu)",
         bt_str(peer_id()),
         handle(),
         ref_count());

  return conn_ref;
}

void LowEnergyConnection::DropRef(LowEnergyConnectionHandle* ref) {
  PW_DCHECK(ref);

  size_t res = refs_.Mutable()->erase(ref);
  PW_CHECK(res == 1u, "DropRef called with wrong connection reference");
  bt_log(DEBUG,
         "gap-le",
         "dropped ref (peer: %s, handle: %#.4x, count: %zu)",
         bt_str(peer_id()),
         handle(),
         ref_count());
}

// Registers this connection with L2CAP and initializes the fixed channel
// protocols.
[[nodiscard]] bool LowEnergyConnection::InitializeFixedChannels() {
  auto self = GetWeakPtr();
  // Ensure error_callback_ is only called once if link_error_cb is called
  // multiple times.
  auto link_error_cb = [self]() {
    if (self.is_alive() && self->error_callback_) {
      self->error_callback_();
    }
  };
  auto update_conn_params_cb = [self](auto params) {
    if (self.is_alive()) {
      self->OnNewLEConnectionParams(params);
    }
  };
  auto security_upgrade_cb = [self](auto handle, auto level, auto cb) {
    if (!self.is_alive()) {
      return;
    }

    bt_log(INFO,
           "gap-le",
           "received security upgrade request on L2CAP channel (level: %s, "
           "peer: %s, handle: %#.4x)",
           sm::LevelToString(level),
           bt_str(self->peer_id()),
           handle);
    PW_CHECK(self->handle() == handle);
    self->OnSecurityRequest(level, std::move(cb));
  };
  l2cap::ChannelManager::LEFixedChannels fixed_channels =
      l2cap_->AddLEConnection(link_->handle(),
                              link_->role(),
                              std::move(link_error_cb),
                              update_conn_params_cb,
                              security_upgrade_cb);

  return OnL2capFixedChannelsOpened(std::move(fixed_channels.att),
                                    std::move(fixed_channels.smp),
                                    connection_options_);
}

// Used to respond to protocol/service requests for increased security.
void LowEnergyConnection::OnSecurityRequest(sm::SecurityLevel level,
                                            sm::ResultFunction<> cb) {
  PW_CHECK(sm_);
  sm_->UpgradeSecurity(
      level,
      [callback = std::move(cb), peer_id = peer_id(), handle = handle()](
          sm::Result<> status, const auto& sp) {
        bt_log(INFO,
               "gap-le",
               "pairing status: %s, properties: %s (peer: %s, handle: %#.4x)",
               bt_str(status),
               bt_str(sp),
               bt_str(peer_id),
               handle);
        callback(status);
      });
}

// Handles a pairing request (i.e. security upgrade) received from "higher
// levels", likely initiated from GAP. This will only be used by pairing
// requests that are initiated in the context of testing. May only be called on
// an already-established connection.
void LowEnergyConnection::UpgradeSecurity(sm::SecurityLevel level,
                                          sm::BondableMode bondable_mode,
                                          sm::ResultFunction<> cb) {
  PW_CHECK(sm_);
  sm_->set_bondable_mode(bondable_mode);
  OnSecurityRequest(level, std::move(cb));
}

void LowEnergyConnection::set_security_mode(LESecurityMode mode) {
  PW_CHECK(sm_);
  sm_->set_security_mode(mode);
}

sm::BondableMode LowEnergyConnection::bondable_mode() const {
  PW_CHECK(sm_);
  return sm_->bondable_mode();
}

sm::SecurityProperties LowEnergyConnection::security() const {
  PW_CHECK(sm_);
  return sm_->security();
}

// Cancels any on-going pairing procedures and sets up SMP to use the provided
// new I/O capabilities for future pairing procedures.
void LowEnergyConnection::ResetSecurityManager(sm::IOCapability ioc) {
  sm_->Reset(ioc);
}

void LowEnergyConnection::OnInterrogationComplete() {
  PW_CHECK(!interrogation_completed_);
  interrogation_completed_ = true;
  MaybeUpdateConnectionParameters();
}

void LowEnergyConnection::OpenL2capChannel(l2cap::Psm psm,
                                           l2cap::ChannelParameters params,
                                           l2cap::ChannelCallback cb) {
  bt_log(DEBUG,
         "gap-le",
         "opening l2cap channel on psm %#.4x (peer: %s)",
         psm,
         bt_str(peer_id()));
  l2cap_->OpenL2capChannel(link()->handle(), psm, params, std::move(cb));
}

iso::AcceptCisStatus LowEnergyConnection::AcceptCis(
    iso::CigCisIdentifier id, iso::CisEstablishedCallback cb) {
  if (!iso_mgr_) {
    return iso::AcceptCisStatus::kNotSupported;
  }
  if (role() != pw::bluetooth::emboss::ConnectionRole::PERIPHERAL) {
    return iso::AcceptCisStatus::kNotPeripheral;
  }
  return iso_mgr_->AcceptCis(id, std::move(cb));
}

void LowEnergyConnection::AttachInspect(inspect::Node& parent,
                                        std::string name) {
  inspect_node_ = parent.CreateChild(name);
  inspect_properties_.peer_id = inspect_node_.CreateString(
      kInspectPeerIdPropertyName, peer_id().ToString());
  inspect_properties_.peer_address = inspect_node_.CreateString(
      kInspectPeerAddressPropertyName,
      link_.get() ? link_->peer_address().ToString() : "");
  int64_t time_ns = create_time_.time_since_epoch().count();
  inspect_properties_.connected_time = inspect_node_.CreateInt(
      kInspectConnectionCompletedTimePropertyName, time_ns);
  refs_.AttachInspect(inspect_node_, kInspectRefsPropertyName);
}

void LowEnergyConnection::StartConnectionPauseTimeout() {
  if (link_->role() == pw::bluetooth::emboss::ConnectionRole::CENTRAL) {
    StartConnectionPauseCentralTimeout();
  } else {
    StartConnectionPausePeripheralTimeout();
  }
}

void LowEnergyConnection::RegisterEventHandlers() {
  auto self = GetWeakPtr();
  conn_update_cmpl_handler_id_ = cmd_->AddLEMetaEventHandler(
      hci_spec::kLEConnectionUpdateCompleteSubeventCode,
      [self](const hci::EventPacket& event) {
        if (self.is_alive()) {
          self->OnLEConnectionUpdateComplete(event);
          return hci::CommandChannel::EventCallbackResult::kContinue;
        }
        return hci::CommandChannel::EventCallbackResult::kRemove;
      });
  remote_conn_param_req_handler_id_ = cmd_->AddLEMetaEventHandler(
      pw::bluetooth::emboss::LeSubEventCode::
          REMOTE_CONNECTION_PARAMETER_REQUEST,
      [self](const hci::EventPacket& event) {
        if (self.is_alive()) {
          self->OnLERemoteConnectionParameterRequest(event);
          return hci::CommandChannel::EventCallbackResult::kContinue;
        }
        return hci::CommandChannel::EventCallbackResult::kRemove;
      });
}

// Connection parameter updates by the peripheral are not allowed until the
// central has been idle for kLEConnectionPauseCentral and
// kLEConnectionPausePeripheral has passed since the connection was established
// (Core Spec v5.2, Vol 3, Part C, Sec 9.3.12).
// TODO(fxbug.dev/42159733): Wait to update connection parameters until all
// initialization procedures have completed.
void LowEnergyConnection::StartConnectionPausePeripheralTimeout() {
  PW_CHECK(!conn_pause_peripheral_timeout_.has_value());
  conn_pause_peripheral_timeout_.emplace(
      dispatcher_, [this](pw::async::Context /*ctx*/, pw::Status status) {
        if (!status.ok()) {
          return;
        }
        // Destroying this task will invalidate the capture list,
        // so we need to save a self pointer.
        auto self = this;
        conn_pause_peripheral_timeout_.reset();
        self->MaybeUpdateConnectionParameters();
      });
  conn_pause_peripheral_timeout_->PostAfter(kLEConnectionPausePeripheral);
}

// Connection parameter updates by the central are not allowed until the central
// is idle and the peripheral has been idle for kLEConnectionPauseCentral (Core
// Spec v5.2, Vol 3, Part C, Sec 9.3.12).
// TODO(fxbug.dev/42159733): Wait to update connection parameters until all
// initialization procedures have completed.
void LowEnergyConnection::StartConnectionPauseCentralTimeout() {
  PW_CHECK(!conn_pause_central_timeout_.has_value());
  conn_pause_central_timeout_.emplace(
      dispatcher_, [this](pw::async::Context /*ctx*/, pw::Status status) {
        if (!status.ok()) {
          return;
        }
        // Destroying this task will invalidate the capture list, so
        // we need to save a self pointer.
        auto self = this;
        conn_pause_central_timeout_.reset();
        self->MaybeUpdateConnectionParameters();
      });
  conn_pause_central_timeout_->PostAfter(kLEConnectionPauseCentral);
}

bool LowEnergyConnection::OnL2capFixedChannelsOpened(
    l2cap::Channel::WeakPtr att,
    l2cap::Channel::WeakPtr smp,
    LowEnergyConnectionOptions connection_options) {
  bt_log(DEBUG,
         "gap-le",
         "ATT and SMP fixed channels open (peer: %s)",
         bt_str(peer_id()));

  // Obtain the local I/O capabilities from the delegate. Default to
  // NoInputNoOutput if no delegate is available.
  auto io_cap = sm::IOCapability::kNoInputNoOutput;
  if (conn_mgr_->pairing_delegate().is_alive()) {
    io_cap = conn_mgr_->pairing_delegate()->io_capability();
  }
  LESecurityMode security_mode = conn_mgr_->security_mode();
  sm_ = conn_mgr_->sm_factory_func()(link_->GetWeakPtr(),
                                     std::move(smp),
                                     io_cap,
                                     weak_delegate_.GetWeakPtr(),
                                     connection_options.bondable_mode,
                                     security_mode,
                                     dispatcher_,
                                     peer_);
  if (!sm_) {
    return false;
  }

  return InitializeGatt(std::move(att), connection_options.service_uuid);
}

void LowEnergyConnection::OnNewLEConnectionParams(
    const hci_spec::LEPreferredConnectionParameters& params) {
  bt_log(INFO,
         "gap-le",
         "LE connection parameters received (peer: %s, handle: %#.4x)",
         bt_str(peer_id()),
         link_->handle());

  PW_CHECK(peer_.is_alive());

  peer_->MutLe().SetPreferredConnectionParameters(params);

  if (IsInitializationInProgress()) {
    // LogicalLink has already sent an L2CAP Connection Parameter Update
    // Response with "accepted" before invoking this callback. Deferring the
    // HCI_LE_Connection_Update until initialization finishes is allowed because
    // GAP only requires the central to initiate the update within
    // TGAP(conn_param_timeout) (30 s; Core Spec v6.2, Vol 3, Part C, 9.3.9.2).
    bt_log(DEBUG,
           "gap-le",
           "deferring LE connection parameter update until initialization "
           "completes (peer: %s, handle: %#.4x)",
           bt_str(peer_id()),
           link_->handle());
    return;
  }

  connection_parameters_update_requested_ = true;
  UpdateConnectionParams(params);
}

void LowEnergyConnection::RequestConnectionParameterUpdate(
    const hci_spec::LEPreferredConnectionParameters& params) {
  PW_CHECK(link_->role() == pw::bluetooth::emboss::ConnectionRole::PERIPHERAL,
           "tried to send connection parameter update request as central");

  PW_CHECK(peer_.is_alive());
  // Ensure interrogation has completed.
  PW_CHECK(peer_->le()->feature_interrogation_complete());

  bool peer_supports_ll_conn_param_req =
      peer_->le()->features().has_value() &&
      (peer_->le()->features().value() &
       static_cast<uint64_t>(hci_spec::LESupportedFeature::
                                 kConnectionParametersRequestProcedure));
  bool ll_connection_parameters_req_supported =
      local_supports_ll_conn_param_req_ && peer_supports_ll_conn_param_req;

  bt_log(TRACE,
         "gap-le",
         "ll connection parameters req procedure supported: %s "
         "(local: %s, peer: %s)",
         ll_connection_parameters_req_supported ? "true" : "false",
         local_supports_ll_conn_param_req_ ? "true" : "false",
         peer_supports_ll_conn_param_req ? "true" : "false");

  if (ll_connection_parameters_req_supported) {
    auto self = weak_self_.GetWeakPtr();
    auto status_cb = [self, params](hci::Result<> status) {
      if (!self.is_alive()) {
        return;
      }

      self->HandleRequestConnectionParameterUpdateCommandStatus(params, status);
    };

    UpdateConnectionParams(params, std::move(status_cb));
  } else {
    L2capRequestConnectionParameterUpdate(params);
  }
}

void LowEnergyConnection::HandleRequestConnectionParameterUpdateCommandStatus(
    hci_spec::LEPreferredConnectionParameters params, hci::Result<> status) {
  // The next LE Connection Update complete event is for this command iff the
  // command |status| is success.
  if (status.is_error()) {
    if (status ==
        ToResult(
            pw::bluetooth::emboss::StatusCode::UNSUPPORTED_REMOTE_FEATURE)) {
      // Retry connection parameter update with l2cap if the peer doesn't
      // support LL procedure.
      bt_log(INFO,
             "gap-le",
             "peer does not support HCI LE Connection Update command, trying "
             "l2cap request (peer: %s)",
             bt_str(peer_id()));
      L2capRequestConnectionParameterUpdate(params);
    }
    return;
  }

  // Note that this callback is for the Connection Update Complete event, not
  // the Connection Update status event, which is handled by the above code (see
  // v5.2, Vol. 4, Part E 7.7.15 / 7.7.65.3).
  le_conn_update_complete_command_callback_ =
      [this, params](pw::bluetooth::emboss::StatusCode completion_status) {
        // Retry connection parameter update with l2cap if the peer doesn't
        // support LL procedure.
        if (completion_status ==
            pw::bluetooth::emboss::StatusCode::UNSUPPORTED_REMOTE_FEATURE) {
          bt_log(INFO,
                 "gap-le",
                 "peer does not support HCI LE Connection Update command, "
                 "trying l2cap request "
                 "(peer: %s)",
                 bt_str(peer_id()));
          L2capRequestConnectionParameterUpdate(params);
        }
      };
}

void LowEnergyConnection::L2capRequestConnectionParameterUpdate(
    const hci_spec::LEPreferredConnectionParameters& params) {
  PW_CHECK(
      link_->role() == pw::bluetooth::emboss::ConnectionRole::PERIPHERAL,
      "tried to send l2cap connection parameter update request as central");

  bt_log(DEBUG,
         "gap-le",
         "sending l2cap connection parameter update request (peer: %s)",
         bt_str(peer_id()));

  auto response_cb = [handle = handle(), peer_id = peer_id()](bool accepted) {
    if (accepted) {
      bt_log(DEBUG,
             "gap-le",
             "peer accepted l2cap connection parameter update request (peer: "
             "%s, handle: %#.4x)",
             bt_str(peer_id),
             handle);
    } else {
      bt_log(INFO,
             "gap-le",
             "peer rejected l2cap connection parameter update request (peer: "
             "%s, handle: %#.4x)",
             bt_str(peer_id),
             handle);
    }
  };

  // TODO(fxbug.dev/42126716): don't send request until after
  // kLEConnectionParameterTimeout of an l2cap conn parameter update response
  // being received (Core Spec v5.2, Vol 3, Part C, Sec 9.3.9).
  l2cap_->RequestConnectionParameterUpdate(
      handle(), params, std::move(response_cb));
}

void LowEnergyConnection::UpdateConnectionParams(
    const hci_spec::LEPreferredConnectionParameters& params,
    StatusCallback status_cb) {
  if (!params.IsValid()) {
    bt_log(WARN,
           "gap-le",
           "invalid LE conn params (peer: %s, handle: %#.4x, min: %#.4x, "
           "max: %#.4x, latency: %#.4x, timeout: %#.4x)",
           bt_str(peer_id()),
           handle(),
           params.min_interval(),
           params.max_interval(),
           params.max_latency(),
           params.supervision_timeout());
    if (status_cb) {
      status_cb(ToResult(HostError::kInvalidParameters));
    }
    return;
  }

  bt_log(DEBUG,
         "gap-le",
         "updating connection parameters (peer: %s)",
         bt_str(peer_id()));
  auto command = hci::CommandPacket::New<
      pw::bluetooth::emboss::LEConnectionUpdateCommandWriter>(
      hci_spec::kLEConnectionUpdate);
  auto view = command.view_t();
  view.connection_handle().Write(handle());
  view.connection_interval_min().Write(params.min_interval());
  view.connection_interval_max().Write(params.max_interval());
  view.max_latency().Write(params.max_latency());
  view.supervision_timeout().Write(params.supervision_timeout());
  view.min_connection_event_length().Write(0x0000);
  view.max_connection_event_length().Write(0x0000);

  auto status_cb_wrapper = [handle = handle(), cb = std::move(status_cb)](
                               auto, const hci::EventPacket& event) mutable {
    PW_CHECK(event.event_code() == hci_spec::kCommandStatusEventCode);
    HCI_IS_ERROR(event,
                 TRACE,
                 "gap-le",
                 "controller rejected connection parameters (handle: %#.4x)",
                 handle);
    if (cb) {
      cb(event.ToResult());
    }
  };

  cmd_->SendCommand(std::move(command),
                    std::move(status_cb_wrapper),
                    hci_spec::kCommandStatusEventCode)
      .IgnoreError();
}

void LowEnergyConnection::OnLEConnectionUpdateComplete(
    const hci::EventPacket& event) {
  PW_CHECK(event.event_code() == hci_spec::kLEMetaEventCode);
  auto view = event.view<pw::bluetooth::emboss::LEMetaEventView>();
  PW_CHECK(view.subevent_code().Read() ==
           hci_spec::kLEConnectionUpdateCompleteSubeventCode);

  auto payload = event.view<
      pw::bluetooth::emboss::LEConnectionUpdateCompleteSubeventView>();
  hci_spec::ConnectionHandle handle = payload.connection_handle().Read();

  // Ignore events for other connections.
  if (handle != link_->handle()) {
    return;
  }

  // This event may be the result of the LE Connection Update command.
  if (le_conn_update_complete_command_callback_) {
    le_conn_update_complete_command_callback_(payload.status().Read());
  }

  if (payload.status().Read() != pw::bluetooth::emboss::StatusCode::SUCCESS) {
    bt_log(WARN,
           "gap-le",
           "HCI LE Connection Update Complete event with error "
           "(peer: %s, status: %s, handle: %#.4x)",
           bt_str(peer_id()),
           bt_str(ToResult(payload.status().Read())),
           handle);

    return;
  }

  hci_spec::LEConnectionParameters params(
      payload.connection_interval().UncheckedRead(),
      payload.peripheral_latency().UncheckedRead(),
      payload.supervision_timeout().UncheckedRead());

  bt_log(INFO,
         "gap-le",
         "conn. parameters updated (peer: %s, %s)",
         bt_str(peer_id()),
         bt_str(params));

  link_->set_low_energy_parameters(params);

  PW_CHECK(peer_.is_alive());
  peer_->MutLe().SetConnectionParameters(params);
}

void LowEnergyConnection::OnLERemoteConnectionParameterRequest(
    const hci::EventPacket& event) {
  PW_CHECK(event.event_code() == hci_spec::kLEMetaEventCode);
  auto view = event.unchecked_view<pw::bluetooth::emboss::LEMetaEventView>();
  if (!view.IsComplete()) {
    bt_log(WARN,
           "gap-le",
           "malformed LE meta event while handling remote connection parameter "
           "request");
    return;
  }
  PW_CHECK(view.subevent_code_enum().Read() ==
           pw::bluetooth::emboss::LeSubEventCode::
               REMOTE_CONNECTION_PARAMETER_REQUEST);

  auto payload = event.unchecked_view<
      pw::bluetooth::emboss::LERemoteConnectionParameterRequestSubeventView>();
  if (!payload.IsComplete()) {
    bt_log(WARN,
           "gap-le",
           "malformed HCI LE Remote Connection Parameter Request event");
    return;
  }

  hci_spec::ConnectionHandle handle =
      payload.connection_handle().UncheckedRead();
  if (handle != link_->handle()) {
    return;
  }

  hci_spec::LEPreferredConnectionParameters params(
      payload.interval_min().UncheckedRead(),
      payload.interval_max().UncheckedRead(),
      payload.max_latency().UncheckedRead(),
      payload.timeout().UncheckedRead());

  if (!params.IsValid()) {
    bt_log(DEBUG,
           "gap-le",
           "rejecting invalid remote LE connection parameters (peer: %s, "
           "handle: %#.4x, min: %#.4x, max: %#.4x, latency: %#.4x, "
           "timeout: %#.4x)",
           bt_str(peer_id()),
           handle,
           params.min_interval(),
           params.max_interval(),
           params.max_latency(),
           params.supervision_timeout());
    SendLERemoteConnectionParameterRequestNegativeReply(
        handle,
        pw::bluetooth::emboss::StatusCode::UNACCEPTABLE_CONNECTION_PARAMETERS);
    return;
  }

  if (link_->role() == pw::bluetooth::emboss::ConnectionRole::CENTRAL) {
    PW_CHECK(peer_.is_alive());
    peer_->MutLe().SetPreferredConnectionParameters(params);

    if (IsInitializationInProgress()) {
      // Although GAP allows a peripheral-initiated update to end the initial
      // fast interval, peripherals should not request an update within
      // TGAP(conn_pause_peripheral) (5 s; Core Spec v6.2, Vol 3, Part C,
      // 9.3.12.2), so this only defers early requests.
      // Reject immediately instead of holding the HCI reply so the controller
      // closes the LL procedure rather than leaving it open (T_PRT is 40 s and
      // an open procedure blocks other instant-based LL procedures; Vol 6,
      // Part B, 5.2-5.3). The cached parameters are applied once initialization
      // finishes.
      bt_log(DEBUG,
             "gap-le",
             "rejecting remote LE connection parameter request during "
             "initialization; will apply cached parameters after (peer: %s, "
             "handle: %#.4x)",
             bt_str(peer_id()),
             handle);
      SendLERemoteConnectionParameterRequestNegativeReply(
          handle,
          pw::bluetooth::emboss::StatusCode::
              UNACCEPTABLE_CONNECTION_PARAMETERS);
      return;
    }
    connection_parameters_update_requested_ = true;
  } else {
    // The Central has explicitly negotiated connection parameters for this
    // link, so do not overwrite them with default parameters when
    // kLEConnectionPausePeripheral expires.
    conn_pause_peripheral_timeout_.reset();
    connection_parameters_update_requested_ = true;
  }

  bt_log(DEBUG,
         "gap-le",
         "accepting remote LE connection parameter request (peer: %s, handle: "
         "%#.4x)",
         bt_str(peer_id()),
         handle);

  auto command = hci::CommandPacket::New<
      pw::bluetooth::emboss::
          LERemoteConnectionParameterRequestReplyCommandWriter>(
      pw::bluetooth::emboss::OpCode::
          LE_REMOTE_CONNECTION_PARAMETER_REQUEST_REPLY);
  auto cmd_view = command.view_t();
  cmd_view.connection_handle().Write(handle);
  cmd_view.interval_min().Write(params.min_interval());
  cmd_view.interval_max().Write(params.max_interval());
  cmd_view.max_latency().Write(params.max_latency());
  cmd_view.timeout().Write(params.supervision_timeout());
  cmd_view.min_connection_event_length().Write(0x0000);
  cmd_view.max_connection_event_length().Write(0x0000);

  auto status_cb = [handle](auto, const hci::EventPacket& status_event) {
    HCI_IS_ERROR(status_event,
                 TRACE,
                 "gap-le",
                 "controller rejected LE Remote Connection Parameter Request "
                 "Reply (handle: %#.4x)",
                 handle);
  };
  cmd_->SendCommand(std::move(command), std::move(status_cb)).IgnoreError();
}

void LowEnergyConnection::SendLERemoteConnectionParameterRequestNegativeReply(
    hci_spec::ConnectionHandle handle,
    pw::bluetooth::emboss::StatusCode reason) {
  auto command = hci::CommandPacket::New<
      pw::bluetooth::emboss::
          LERemoteConnectionParameterRequestNegativeReplyCommandWriter>(
      pw::bluetooth::emboss::OpCode::
          LE_REMOTE_CONNECTION_PARAMETER_REQUEST_NEGATIVE_REPLY);
  auto cmd_view = command.view_t();
  cmd_view.connection_handle().Write(handle);
  cmd_view.reason().Write(reason);
  auto status_cb = [handle](auto, const hci::EventPacket& status_event) {
    HCI_IS_ERROR(
        status_event,
        TRACE,
        "gap-le",
        "controller rejected LE Remote Connection Parameter Request Negative "
        "Reply (handle: %#.4x)",
        handle);
  };
  cmd_->SendCommand(std::move(command), std::move(status_cb)).IgnoreError();
}

bool LowEnergyConnection::IsInitializationInProgress() const {
  // TODO(b/587398825): Also return true while GATT service discovery, pairing,
  // or profile setup is in progress.
  return conn_pause_central_timeout_.has_value() ||
         conn_pause_peripheral_timeout_.has_value() ||
         !interrogation_completed_;
}

void LowEnergyConnection::MaybeUpdateConnectionParameters() {
  if (connection_parameters_update_requested_ || IsInitializationInProgress()) {
    return;
  }

  if (link_->role() == pw::bluetooth::emboss::ConnectionRole::CENTRAL) {
    PW_CHECK(peer_.is_alive());
    if (!preferred_conn_params_read_complete_ &&
        !peer_->le()->preferred_connection_parameters().has_value()) {
      return;
    }

    connection_parameters_update_requested_ = true;

    // If the GAP service preferred connection parameters characteristic was not
    // available, fall back to the default parameters.
    auto conn_params = peer_->le()->preferred_connection_parameters().value_or(
        kDefaultPreferredConnectionParameters);
    UpdateConnectionParams(conn_params);
  } else {
    connection_parameters_update_requested_ = true;
    RequestConnectionParameterUpdate(kDefaultPreferredConnectionParameters);
  }
}

bool LowEnergyConnection::InitializeGatt(l2cap::Channel::WeakPtr att_channel,
                                         std::optional<UUID> service_uuid) {
  att_bearer_ = att::Bearer::Create(std::move(att_channel), dispatcher_);
  if (!att_bearer_) {
    // This can happen if the link closes before the Bearer activates the
    // channel.
    bt_log(WARN, "gatt", "failed to initialize ATT bearer");
    return false;
  }

  // The att::Bearer object is owned by LowEnergyConnection, so it outlives the
  // gatt::Server and Client objects. As such, they can safely take WeakPtrs to
  // the Bearer.
  auto server_factory =
      [att_bearer = att_bearer_->GetWeakPtr()](
          PeerId peer_id,
          gatt::LocalServiceManager::WeakPtr local_services) mutable {
        return gatt::Server::Create(
            peer_id, std::move(local_services), std::move(att_bearer));
      };
  std::unique_ptr<gatt::Client> gatt_client =
      gatt::Client::Create(att_bearer_->GetWeakPtr());
  gatt_->AddConnection(
      peer_id(), std::move(gatt_client), std::move(server_factory));

  std::vector<UUID> service_uuids;
  if (service_uuid) {
    // TODO(fxbug.dev/42144310): De-duplicate services.
    service_uuids = {*service_uuid, kGenericAccessService};
  }
  gatt_->InitializeClient(peer_id(), std::move(service_uuids));

  auto self = weak_self_.GetWeakPtr();
  gatt_->ListServices(
      peer_id(), {kGenericAccessService}, [self](auto status, auto services) {
        if (self.is_alive()) {
          self->OnGattServicesResult(status, std::move(services));
        }
      });

  return true;
}

void LowEnergyConnection::OnGattServicesResult(att::Result<> status,
                                               gatt::ServiceList services) {
  if (bt_is_error(status,
                  INFO,
                  "gap-le",
                  "error discovering GAP service (peer: %s)",
                  bt_str(peer_id()))) {
    preferred_conn_params_read_complete_ = true;
    MaybeUpdateConnectionParameters();
    return;
  }

  if (services.empty()) {
    // The GAP service is mandatory for both central and peripheral, so this is
    // unexpected.
    bt_log(
        INFO, "gap-le", "GAP service not found (peer: %s)", bt_str(peer_id()));
    preferred_conn_params_read_complete_ = true;
    MaybeUpdateConnectionParameters();
    return;
  }

  gap_service_client_.emplace(peer_id(), services.front());
  auto self = weak_self_.GetWeakPtr();

  MaybeReadGapServiceIdentity();

  if (peer_->le()->preferred_connection_parameters().has_value()) {
    preferred_conn_params_read_complete_ = true;
    MaybeUpdateConnectionParameters();
    return;
  }

  gap_service_client_->ReadPeripheralPreferredConnectionParameters(
      [self](att::Result<hci_spec::LEPreferredConnectionParameters> result) {
        if (!self.is_alive()) {
          return;
        }

        if (!self->peer_->le()->preferred_connection_parameters().has_value()) {
          if (result.is_error()) {
            bt_log(INFO,
                   "gap-le",
                   "error reading peripheral preferred connection parameters "
                   "(status: %s, peer: %s)",
                   ::bt::internal::ToString(result).c_str(),
                   bt_str(self->peer_id()));
          } else {
            auto params = result.value();
            self->peer_->MutLe().SetPreferredConnectionParameters(params);
          }
        }

        self->preferred_conn_params_read_complete_ = true;
        self->MaybeUpdateConnectionParameters();
      });
}

void LowEnergyConnection::MaybeReadGapServiceIdentity() {
  if (!gap_service_client_.has_value() || gap_service_identity_requested_) {
    return;
  }

  // After a peer is bonded, don't update its identity information (name and
  // appearance) until an encrypted connection has been established. Like
  // advertising data and inquiry results, GAP service values read over an
  // unencrypted link are unauthenticated.
  if (peer_->bonded() && !sm_->security().encrypted()) {
    bt_log(INFO,
           "gap-le",
           "deferring GAP service name and appearance read for bonded peer "
           "until link is encrypted (peer: %s)",
           bt_str(peer_id()));
    return;
  }
  gap_service_identity_requested_ = true;

  auto self = weak_self_.GetWeakPtr();
  gap_service_client_->ReadDeviceName([self](att::Result<std::string> result) {
    if (!self.is_alive() || result.is_error()) {
      return;
    }
    // Don't update a bonded peer's name unless the link is encrypted.
    if (self->peer_->bonded() && !self->sm_->security().encrypted()) {
      return;
    }

    self->peer_->RegisterName(result.value(),
                              Peer::NameSource::kGenericAccessService);
  });

  gap_service_client_->ReadAppearance([self](att::Result<uint16_t> result) {
    if (!self.is_alive() || result.is_error()) {
      return;
    }
    // Don't update a bonded peer's appearance unless the link is encrypted.
    if (self->peer_->bonded() && !self->sm_->security().encrypted()) {
      return;
    }

    self->peer_->SetAppearance(result.value());
  });
}

void LowEnergyConnection::CloseRefs() {
  // A closed callback may release or destroy other handles, which removes them
  // from |refs_| (see AddRef()). Remove each handle before notifying it so that
  // iteration is not invalidated and released handles are never visited.
  while (!refs_->empty()) {
    LowEnergyConnectionHandle* ref = *refs_->begin();
    refs_.Mutable()->erase(ref);
    ref->MarkClosed();
  }
}

void LowEnergyConnection::OnPairingComplete(sm::Result<> status) {
  bt_log(INFO,
         "gap-le",
         "pairing complete (status: %s, peer: %s)",
         bt_str(status),
         bt_str(peer_id()));

  if (!conn_mgr_.is_alive()) {
    return;
  }

  auto delegate = conn_mgr_->pairing_delegate();
  if (delegate.is_alive()) {
    delegate->CompletePairing(peer_id(), status);
  }
}

void LowEnergyConnection::OnAuthenticationFailure(hci::Result<> status) {
  // TODO(armansito): Clear bonding data from the remote peer cache as any
  // stored link key is not valid.
  bt_log(WARN,
         "gap-le",
         "link layer authentication failed (status: %s, peer: %s)",
         bt_str(status),
         bt_str(peer_id()));
}

void LowEnergyConnection::OnNewSecurityProperties(
    const sm::SecurityProperties& sec) {
  bt_log(INFO,
         "gap-le",
         "new link security properties (properties: %s, peer: %s)",
         bt_str(sec),
         bt_str(peer_id()));
  // Update the data plane with the correct link security level.
  l2cap_->AssignLinkSecurityProperties(link_->handle(), sec);

  // The GAP service identity of a bonded peer is only read once the link is
  // encrypted.
  MaybeReadGapServiceIdentity();
}

std::optional<sm::IdentityInfo>
LowEnergyConnection::OnIdentityInformationRequest() {
  if (!conn_mgr_->local_address_delegate()->irk()) {
    bt_log(TRACE, "gap-le", "no local identity information to exchange");
    return std::nullopt;
  }

  bt_log(DEBUG,
         "gap-le",
         "will distribute local identity information (peer: %s)",
         bt_str(peer_id()));
  sm::IdentityInfo id_info;
  id_info.irk = *conn_mgr_->local_address_delegate()->irk();
  id_info.address = conn_mgr_->local_address_delegate()->identity_address();

  return id_info;
}

void LowEnergyConnection::ConfirmPairing(ConfirmCallback confirm) {
  bt_log(INFO,
         "gap-le",
         "pairing delegate request for pairing confirmation w/ no passkey "
         "(peer: %s)",
         bt_str(peer_id()));

  auto delegate = conn_mgr_->pairing_delegate();
  if (!delegate.is_alive()) {
    bt_log(ERROR,
           "gap-le",
           "rejecting pairing without a PairingDelegate! (peer: %s)",
           bt_str(peer_id()));
    confirm(false);
  } else {
    delegate->ConfirmPairing(peer_id(), std::move(confirm));
  }
}

void LowEnergyConnection::DisplayPasskey(uint32_t passkey,
                                         sm::Delegate::DisplayMethod method,
                                         ConfirmCallback confirm) {
  bt_log(INFO,
         "gap-le",
         "pairing delegate request (method: %s, peer: %s)",
         sm::util::DisplayMethodToString(method).c_str(),
         bt_str(peer_id()));

  auto delegate = conn_mgr_->pairing_delegate();
  if (!delegate.is_alive()) {
    bt_log(ERROR, "gap-le", "rejecting pairing without a PairingDelegate!");
    confirm(false);
  } else {
    delegate->DisplayPasskey(peer_id(), passkey, method, std::move(confirm));
  }
}

void LowEnergyConnection::RequestPasskey(PasskeyResponseCallback respond) {
  bt_log(INFO,
         "gap-le",
         "pairing delegate request for passkey entry (peer: %s)",
         bt_str(peer_id()));

  auto delegate = conn_mgr_->pairing_delegate();
  if (!delegate.is_alive()) {
    bt_log(ERROR,
           "gap-le",
           "rejecting pairing without a PairingDelegate! (peer: %s)",
           bt_str(peer_id()));
    respond(-1);
  } else {
    delegate->RequestPasskey(peer_id(), std::move(respond));
  }
}

}  // namespace bt::gap::internal
