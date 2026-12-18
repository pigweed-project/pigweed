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

#include "pw_bluetooth_proxy/hci/sniff_offload_manager.h"

#include <cstddef>
#include <cstdint>

#include "lib/stdcompat/utility.h"
#include "pw_allocator/synchronized_allocator.h"
#include "pw_allocator/testing.h"
#include "pw_assert/check.h"
#include "pw_async2/dispatcher_for_test.h"
#include "pw_async2/simulated_time_provider.h"
#include "pw_bluetooth/hci_android.emb.h"
#include "pw_bluetooth/hci_commands.emb.h"
#include "pw_bluetooth/hci_common.emb.h"
#include "pw_bluetooth/hci_data.emb.h"
#include "pw_bluetooth/hci_events.emb.h"
#include "pw_log/log.h"
#include "pw_status/status.h"
#include "pw_sync/mutex.h"
#include "pw_thread/sleep.h"
#include "pw_thread/test_thread_context.h"
#include "pw_thread/thread.h"
#include "pw_unit_test/framework.h"
#include "pw_unit_test/status_macros.h"

namespace pw::bluetooth::proxy::hci {
namespace {

using HandlerAction = SniffOffloadManager::HandlerAction;

constexpr size_t kAllocatorSize = 1024;
constexpr size_t kInternalAllocatorSize = 512;
constexpr auto kDefaultErrorAction = SniffOffloadManager::ErrorAction::kIgnore;
constexpr auto kDefaultLinkInactivityTimeout = std::chrono::milliseconds(1000);
constexpr size_t kMaxTransitionRetries = 5;
constexpr auto kRetryBackoffBase = std::chrono::milliseconds(50);
constexpr auto kTick = Clock::duration(1);
constexpr uint16_t kConnectionHandle = 0x123;

constexpr HandlerAction kPassthroughResume = {
    .intercept = HandlerAction::Interception::kPassthrough,
    .resume = HandlerAction::Resumption::kResume,
};

constexpr HandlerAction kInterceptResume = {
    .intercept = HandlerAction::Interception::kIntercept,
    .resume = HandlerAction::Resumption::kResume,
};

class SniffOffloadManagerTest : public ::testing::Test {
 protected:
  using EventCode = SniffOffloadManager::EventCode;
  using CommandOpcode = SniffOffloadManager::CommandOpcode;
  using ErrorReason = SniffOffloadManager::ErrorReason;

  struct HostCommand final {
    MultiBuf::Instance buf;
    SniffOffloadManager::CommandOpcode opcode;
  };

  struct ControllerEvent final {
    MultiBuf::Instance buf;
    SniffOffloadManager::EventCode event_code;
  };

  struct SentCommand final {
    MultiBuf::Instance buf;
    SniffOffloadManager::CompletionEvent completion;
    std::optional<CommandOpcode> opcode();
  };

  struct Error final {
    ErrorReason reason;
    std::optional<ConnectionHandle> handle = std::nullopt;
    bool operator==(const Error& other) const;
  };

  struct SniffOffloadParameters final {
    uint16_t sniff_max_interval = 0x0010;
    uint16_t sniff_min_interval = 0x0008;
    uint16_t sniff_attempts = 0x0004;
    uint16_t sniff_timeout = 0x0008;
    uint16_t link_inactivity_timeout =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            kDefaultLinkInactivityTimeout)
            .count();
    uint16_t subrating_max_latency = 0x0008;
    uint16_t subrating_min_remote_timeout = 0x0000;
    uint16_t subrating_min_local_timeout = 0x0000;
    bool allow_exit_sniff_on_rx = true;
    bool allow_exit_sniff_on_tx = true;

    static SniffOffloadParameters Default() { return {}; }
  };

  SniffOffloadManager& MakeSniffOffloadWithHandlers(
      SniffOffloadManager::SendCommandFunc&& send_command,
      SniffOffloadManager::SendEventFunc&& send_event,
      SniffOffloadManager::OnErrorFunc&& on_error,
      SniffStateUpdateCallback state_update_callback = nullptr) {
    return sniff_offload_manager_.emplace(allocator_,
                                          dispatcher_,
                                          std::move(send_command),
                                          std::move(send_event),
                                          std::move(on_error),
                                          time_provider_,
                                          std::move(state_update_callback));
  }

  void DestroySniffOffload() { sniff_offload_manager_.reset(); }

  SniffOffloadManager& sniff_offload_manager() {
    if (!sniff_offload_manager_.has_value()) {
      return MakeSniffOffloadWithHandlers(MakeDefaultSendCommand(),
                                          MakeDefaultSendEvent(),
                                          MakeDefaultOnError());
    }
    return *sniff_offload_manager_;
  }

  Allocator& allocator() { return allocator_; }
  async2::DispatcherForTest& dispatcher() { return dispatcher_; }

  template <typename Fn>
  auto WithTestAllocator(Fn&& fn) {
    auto borrow = allocator_.Borrow();
    return fn(static_cast<decltype(test_allocator_)&>(*borrow));
  }

  DynamicDeque<MultiBuf::Instance>& packets_to_host() {
    return packets_to_host_;
  }
  DynamicDeque<SentCommand>& packets_to_controller() {
    return packets_to_controller_;
  }
  DynamicDeque<Error>& errors() { return errors_; }

  HandlerAction SimulateCommand(MultiBuf::Instance&& buf,
                                CommandOpcode opcode) {
    MultiBuf::Instance moved_buf = std::move(buf);
    auto action = sniff_offload_manager().ProcessCommand(moved_buf, opcode);
    SyncWithDispatcher();
    return action;
  }

  HandlerAction SimulateEvent(MultiBuf::Instance&& buf, EventCode event_code) {
    MultiBuf::Instance moved_buf = std::move(buf);
    auto action = sniff_offload_manager().ProcessEvent(moved_buf, event_code);
    SyncWithDispatcher();
    return action;
  }

  Status SimulateCommandStatus(MultiBuf::Instance&& buf) {
    MultiBuf::Instance moved_buf = std::move(buf);
    auto status = sniff_offload_manager().ProcessCommandStatus(moved_buf);
    SyncWithDispatcher();
    return status;
  }

  HandlerAction Simulate(HostCommand&& command) {
    return SimulateCommand(std::move(command.buf), command.opcode);
  }

  HandlerAction Simulate(ControllerEvent&& event) {
    return SimulateEvent(std::move(event.buf), event.event_code);
  }

  void SimulateAclActivity(uint16_t handle,
                           SniffOffloadManager::Direction direction,
                           bool valid = true);

  void AdvanceTime(Clock::duration duration) {
    time_provider_.AdvanceTime(duration);
    SyncWithDispatcher();
  }

  SniffOffloadManager::SendCommandFunc MakeDefaultSendCommand() {
    return [this](MultiBuf::Instance&& buf,
                  SniffOffloadManager::CompletionEvent completion) -> Status {
      return packets_to_controller_.try_push_back({std::move(buf), completion})
                 ? OkStatus()
                 : Status::ResourceExhausted();
    };
  }

  SniffOffloadManager::SendEventFunc MakeDefaultSendEvent() {
    return [this](MultiBuf::Instance&& buf) -> Status {
      return packets_to_host_.try_push_back(std::move(buf))
                 ? OkStatus()
                 : Status::ResourceExhausted();
    };
  }

  SniffOffloadManager::OnErrorFunc MakeDefaultOnError() {
    return [this](ErrorReason reason, std::optional<ConnectionHandle> handle)
               -> SniffOffloadManager::ErrorAction {
      errors_.push_back({reason, handle});
      return kDefaultErrorAction;
    };
  }

  ControllerEvent ConnectionComplete(
      ConnectionHandle handle,
      emboss::StatusCode status = emboss::StatusCode::SUCCESS,
      emboss::LinkType link_type = emboss::LinkType::ACL);
  ControllerEvent ConnectionComplete(
      std::underlying_type_t<ConnectionHandle> handle,
      std::underlying_type_t<emboss::StatusCode> status =
          cpp23::to_underlying(emboss::StatusCode::SUCCESS),
      std::underlying_type_t<emboss::LinkType> link_type =
          cpp23::to_underlying(emboss::LinkType::ACL)) {
    return ConnectionComplete(ConnectionHandle(handle),
                              emboss::StatusCode(status),
                              emboss::LinkType(link_type));
  }

  ControllerEvent DisconnectionComplete(
      ConnectionHandle handle,
      emboss::StatusCode status = emboss::StatusCode::SUCCESS,
      emboss::StatusCode reason =
          emboss::StatusCode::CONNECTION_TERMINATED_BY_LOCAL_HOST);
  ControllerEvent DisconnectionComplete(
      std::underlying_type_t<ConnectionHandle> handle,
      std::underlying_type_t<emboss::StatusCode> status =
          cpp23::to_underlying(emboss::StatusCode::SUCCESS),
      std::underlying_type_t<emboss::StatusCode> reason = cpp23::to_underlying(
          emboss::StatusCode::CONNECTION_TERMINATED_BY_LOCAL_HOST)) {
    return DisconnectionComplete(ConnectionHandle(handle),
                                 emboss::StatusCode(status),
                                 emboss::StatusCode(reason));
  }

  HostCommand WriteSniffOffloadEnable(bool enable,
                                      bool suppress_mode_change_event = false,
                                      bool suppress_sniff_subrating = false);
  HostCommand WriteSniffOffloadParameters(
      ConnectionHandle handle,
      SniffOffloadParameters&& parameters = SniffOffloadParameters::Default());
  HostCommand WriteSniffOffloadParameters(
      std::underlying_type_t<ConnectionHandle> handle,
      SniffOffloadParameters&& parameters = SniffOffloadParameters::Default()) {
    return WriteSniffOffloadParameters(ConnectionHandle(handle),
                                       std::move(parameters));
  }

  ControllerEvent ModeChangeEvent(
      uint16_t connection_handle,
      emboss::AclConnectionMode mode = emboss::AclConnectionMode::SNIFF,
      emboss::StatusCode status = emboss::StatusCode::SUCCESS);
  ControllerEvent SniffSubratingEvent(uint16_t connection_handle);

  MultiBuf::Instance MakeCommandStatus(CommandOpcode opcode,
                                       emboss::StatusCode status);
  MultiBuf::Instance MakeZeroBuffer(size_t size = 0);
  ControllerEvent MakeLeGetVendorCapabilitiesCommandCompleteEvent(
      size_t size,
      emboss::StatusCode status = emboss::StatusCode::SUCCESS,
      uint8_t version_major = 0,
      uint8_t version_minor = 0);

  bool CheckSniffSubratingSent(
      std::optional<uint16_t> connection_handle = std::nullopt);
  bool CheckSniffModeSent(
      std::optional<uint16_t> connection_handle = std::nullopt);
  bool CheckSniffExitSent(
      std::optional<uint16_t> connection_handle = std::nullopt);
  bool CheckCommandCompleteEventSent(
      std::optional<CommandOpcode> opcode = std::nullopt,
      std::optional<emboss::StatusCode> status = std::nullopt);
  bool CheckCommandStatusEventSent(
      std::optional<CommandOpcode> opcode = std::nullopt,
      std::optional<emboss::StatusCode> status = std::nullopt);

  bool CheckLeGetVendorCapabilitiesCommandCompleteEvent(
      const MultiBuf& event,
      std::optional<emboss::StatusCode> expected_status = std::nullopt,
      std::optional<vendor::android_hci::Capability>
          expected_sniff_offload_support = std::nullopt,
      std::optional<uint8_t> expected_version_major = std::nullopt,
      std::optional<uint8_t> expected_version_minor = std::nullopt);

  bool NoErrors() {
    auto was_empty = errors_.empty();
    errors_.clear();
    return was_empty;
  }

  std::optional<Error> PopLastError() {
    if (errors_.empty()) {
      return std::nullopt;
    }
    auto last = std::move(errors_.back());
    errors_.pop_back();
    return last;
  }

  void SyncWithDispatcher() { dispatcher().RunUntilStalled(); }

 private:
  void TearDown() override { DestroySniffOffload(); }

  Allocator& internal_allocator() { return internal_allocator_; }

  allocator::test::AllocatorForTest<kAllocatorSize> test_allocator_;
  allocator::SynchronizedAllocator<sync::Mutex> allocator_{test_allocator_};
  allocator::test::AllocatorForTest<kInternalAllocatorSize> internal_allocator_;
  allocator::SynchronizedAllocator<sync::Mutex> sync_internal_allocator_{
      internal_allocator_};
  async2::DispatcherForTest dispatcher_;
  async2::SimulatedTimeProvider<Clock> time_provider_;
  std::optional<SniffOffloadManager> sniff_offload_manager_;

  pw::DynamicDeque<MultiBuf::Instance> packets_to_host_{
      sync_internal_allocator_};
  pw::DynamicDeque<SentCommand> packets_to_controller_{
      sync_internal_allocator_};
  pw::DynamicDeque<Error> errors_{sync_internal_allocator_};
};

TEST_F(SniffOffloadManagerTest, CreationAndDestruction) {
  DestroySniffOffload();

  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, CreationAndDestructionActiveConnection) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x0123)), kPassthroughResume);
  EXPECT_EQ(Simulate(ConnectionComplete(0x0456)), kPassthroughResume);
  DestroySniffOffload();

  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, CreationAndDestructionAllConnectionsClosed) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x0123)), kPassthroughResume);
  EXPECT_EQ(Simulate(ConnectionComplete(0x0456)), kPassthroughResume);
  EXPECT_EQ(Simulate(DisconnectionComplete(0x0123)), kPassthroughResume);
  EXPECT_EQ(Simulate(DisconnectionComplete(0x0456)), kPassthroughResume);
  DestroySniffOffload();

  EXPECT_TRUE(NoErrors());
}

// ============================================================================
// POC: ShouldExitSniff operator-precedence bug (CWE-783)
//
// In ShouldExitSniff() the expression
//   should_control() && (dir == kHostToController) ? tx : rx
// parses as
//   (should_control() && (dir == kHostToController)) ? tx : rx
// because && binds tighter than ?:. So whenever should_control() is false the
// ternary unconditionally evaluates parameters_->allow_exit_sniff_on_rx.
// ============================================================================

// Primary variant (controller-only frames, no host commands).
//
// parameters_ is a disengaged std::optional. should_control() is false because
// connection_state() == kPendingParameters. The precedence bug forces a
// dereference of the disengaged optional. This is undefined behaviour: under a
// hardened libc++ it aborts immediately; otherwise it reads heap residue and,
// when that residue is non-zero, drives a PW_CHECK(false) crash inside
// SendExitSniffMode().
//
// The ConnectionFsm node is heap-allocated by DynamicMap::try_emplace via the
// manager's allocator. To model an MCU allocator that does not zero fresh
// blocks, we pre-fill the allocator's entire arena with 0xFF before the
// manager is constructed.
TEST_F(SniffOffloadManagerTest, PocShouldExitSniffDisengagedOptional) {
  // Force manager construction so any up-front allocations (e.g. DynamicMap
  // bookkeeping) land first, then poison every remaining free byte in the
  // arena. On a real device this residue is whatever was previously on the
  // heap; an attacker can influence it via earlier traffic or retry until it
  // is non-zero.
  (void)sniff_offload_manager();
  {
    std::array<void*, 64> held{};
    size_t n = 0;
    for (size_t sz = 768; sz >= 8; sz /= 2) {
      while (n < held.size()) {
        void* p = allocator().Allocate(pw::allocator::Layout(sz, 1));
        if (p == nullptr) {
          break;
        }
        std::memset(p, 0xFF, sz);
        held[n++] = p;
      }
    }
    for (size_t i = 0; i < n; ++i) {
      allocator().Deallocate(held[i]);
    }
  }  // Arena now contains 0xFF residue.

  // (1) Controller -> host: HCI_Connection_Complete. Allocates a fresh
  //     ConnectionFsm with parameters_ == std::nullopt and enabled_ == false.
  EXPECT_EQ(Simulate(ConnectionComplete(kConnectionHandle)),
            kPassthroughResume);

  // (2) Controller -> host: HCI_Mode_Change{SNIFF}. Sets connection_mode_ to
  //     kSniff with no guard on parameters_.
  EXPECT_EQ(Simulate(ModeChangeEvent(kConnectionHandle,
                                     emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);

  // (3) Controller -> host: one ACL data frame. Routes to
  //     HandleInput(AclActivity) -> ShouldExitSniff(kRx) which dereferences
  //     the disengaged parameters_ optional. UB.
  SimulateAclActivity(kConnectionHandle, SniffOffloadManager::Direction::kRx);

  // Not reached when residue is non-zero (-> SendExitSniffMode ->
  // PW_CHECK(false)) or under hardened libc++.
  EXPECT_TRUE(packets_to_controller().empty());
}

// Secondary variant (deterministic crash; host enables, sets parameters, then
// disables offload before the controller drives the link into sniff mode).
//
// parameters_ is engaged with allow_exit_sniff_on_rx = true and
// sniff_max_interval != 0, so connection_state() == kControlStarted, but
// enabled_ == false so should_control() == false. The precedence bug makes
// ShouldExitSniff(kRx) return true regardless, and SendExitSniffMode() then
// hits PW_CHECK(should_control() || connection_state() == kPushActive) which
// is PW_CHECK(false). Deterministic crash, every run.
TEST_F(SniffOffloadManagerTest, PocShouldExitSniffPrecedenceCrash) {
  // Host setup: enable -> connect -> parameters -> disable. This is a
  // perfectly legal API sequence that leaves the FSM with parameters_ engaged
  // but enabled_ == false.
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_EQ(Simulate(ConnectionComplete(kConnectionHandle)),
            kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(kConnectionHandle)),
            kInterceptResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(false)), kInterceptResume);
  packets_to_controller().clear();
  packets_to_host().clear();

  // (1) Controller: HCI_Mode_Change{SNIFF}. connection_mode_ -> kSniff.
  EXPECT_EQ(Simulate(ModeChangeEvent(kConnectionHandle,
                                     emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);

  // (2) Controller: one ACL data frame -> ShouldExitSniff(kRx) returns
  //     parameters_->allow_exit_sniff_on_rx == true despite
  //     should_control() == false -> SendExitSniffMode() ->
  //     PW_CHECK(false || kControlStarted == kPushActive) -> crash.
  SimulateAclActivity(kConnectionHandle, SniffOffloadManager::Direction::kRx);

  // Not reached.
  EXPECT_TRUE(packets_to_controller().empty());
}

TEST_F(SniffOffloadManagerTest, EnableSniffBeforeConnection) {
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(DisconnectionComplete(0x123)), kPassthroughResume);

  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, EnableSniffAfterConnection) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(DisconnectionComplete(0x123)), kPassthroughResume);

  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, AutosniffOnTimeout) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);

  EXPECT_TRUE(CheckSniffModeSent());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, AutoSniffOnTimeoutExitOnRx) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);

  EXPECT_TRUE(CheckSniffModeSent());
  EXPECT_TRUE(NoErrors());

  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kRx);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, AutoSniffOnTimeoutExitOnTx) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);

  EXPECT_TRUE(CheckSniffModeSent());
  EXPECT_TRUE(NoErrors());

  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, AutoSniffOnTimeoutNoExitOnRx) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(
                0x123, {.allow_exit_sniff_on_rx = false})),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);

  EXPECT_TRUE(CheckSniffModeSent());
  EXPECT_TRUE(NoErrors());

  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kRx);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, AutoSniffOnTimeoutNoExitOnTx) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(
                0x123, {.allow_exit_sniff_on_tx = false})),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);

  EXPECT_TRUE(CheckSniffModeSent());
  EXPECT_TRUE(NoErrors());

  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, AutoSniffDelaysOnAclActivityTx) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);

  EXPECT_TRUE(CheckSniffModeSent());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, AutoSniffDelaysOnAclActivityRx) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kRx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kRx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kRx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kRx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kRx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);

  EXPECT_TRUE(CheckSniffModeSent());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, AutoSniffDelaysOnAclActivityMixed) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kRx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kRx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);

  EXPECT_TRUE(CheckSniffModeSent(0x123));
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, AutosniffResetsTimerOnModeChangeActive) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout * 2 / 3 + kTick);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::ACTIVE)),
            kPassthroughResume);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout * 2 / 3 + kTick);
  EXPECT_FALSE(CheckSniffModeSent());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout * 2 / 3 + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x123));
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, AutosniffDoesNotSendSniffModeIfAlreadySniff) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout * 2 / 3 + kTick);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout * 2 / 3 + kTick);
  EXPECT_FALSE(CheckSniffModeSent());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout * 2 / 3 + kTick);
  EXPECT_FALSE(CheckSniffModeSent());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, AutosniffTreatsHoldModeAsSniff) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout * 2 / 3 + kTick);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::HOLD)),
            kPassthroughResume);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout * 2 / 3 + kTick);
  EXPECT_FALSE(CheckSniffModeSent());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout * 2 / 3 + kTick);
  EXPECT_FALSE(CheckSniffModeSent());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, AutosniffDisable) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(false)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2 + kTick);

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest,
       AclActivityInSniffModeWhenDisabledDoesNotCrash) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(false)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);
  EXPECT_TRUE(NoErrors());

  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kRx);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, SuppressModeChange) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true, true, true)),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(ModeChangeEvent(0x123)), kInterceptResume);
  EXPECT_TRUE(NoErrors());
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true, true, false)),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(ModeChangeEvent(0x123)), kInterceptResume);
  EXPECT_TRUE(NoErrors());
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true, false, true)),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(ModeChangeEvent(0x123)), kPassthroughResume);
  EXPECT_TRUE(NoErrors());
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true, false, false)),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(ModeChangeEvent(0x123)), kPassthroughResume);
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, SuppressSniffSubrating) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true, true, true)),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(SniffSubratingEvent(0x123)), kInterceptResume);
  EXPECT_TRUE(NoErrors());
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true, true, false)),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(SniffSubratingEvent(0x123)), kPassthroughResume);
  EXPECT_TRUE(NoErrors());
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true, false, true)),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(SniffSubratingEvent(0x123)), kInterceptResume);
  EXPECT_TRUE(NoErrors());
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true, false, false)),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(SniffSubratingEvent(0x123)), kPassthroughResume);
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, PushActiveFromPending) {
  EXPECT_EQ(Simulate(ConnectionComplete(kConnectionHandle)),
            kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE));

  // Send parameters with sniff_max_interval = 0
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(kConnectionHandle,
                                                 {.sniff_max_interval = 0})),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));

  // Should send Exit Sniff Mode
  EXPECT_TRUE(CheckSniffExitSent(kConnectionHandle));
  EXPECT_TRUE(NoErrors());

  // Timer should be stopped, so advancing time should not send anything.
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, PushActiveFromControlStarted) {
  EXPECT_EQ(Simulate(ConnectionComplete(kConnectionHandle)),
            kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE));

  // Send normal parameters
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(kConnectionHandle)),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));
  EXPECT_TRUE(CheckSniffSubratingSent(kConnectionHandle));

  // Send parameters with sniff_max_interval = 0
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(kConnectionHandle,
                                                 {.sniff_max_interval = 0})),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));

  // Should send Exit Sniff Mode
  EXPECT_TRUE(CheckSniffExitSent(kConnectionHandle));
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, TransitionFromPushActiveToControlStarted) {
  EXPECT_EQ(Simulate(ConnectionComplete(kConnectionHandle)),
            kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE));

  // Send parameters with sniff_max_interval = 0
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(kConnectionHandle,
                                                 {.sniff_max_interval = 0})),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));
  EXPECT_TRUE(CheckSniffExitSent(kConnectionHandle));

  // Send normal parameters
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(kConnectionHandle)),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));

  // Should send Sniff Subrating
  EXPECT_TRUE(CheckSniffSubratingSent(kConnectionHandle));
  EXPECT_TRUE(NoErrors());

  // Timer should be started, so advancing time should send Sniff Mode.
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(kConnectionHandle));
  EXPECT_TRUE(NoErrors());
}

// Verify that if normal parameters are received while disabled after a
// connection was in Push Active mode (which deregistered timeout_task_),
// subsequently enabling offload restarts the inactivity timeout timer and
// triggers Sniff Mode after timeout.
TEST_F(SniffOffloadManagerTest,
       TransitionFromPushActiveToControlStartedWhileDisabled) {
  EXPECT_EQ(Simulate(ConnectionComplete(kConnectionHandle)),
            kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE));

  // Send parameters with sniff_max_interval = 0 to enter Push Active mode and
  // Stop() the timer.
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(kConnectionHandle,
                                                 {.sniff_max_interval = 0})),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));
  EXPECT_TRUE(CheckSniffExitSent(kConnectionHandle));

  // Disable sniff offload manager.
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(false)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE));

  // Send normal parameters while disabled (returns early without calling
  // Start()).
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(kConnectionHandle)),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));
  EXPECT_FALSE(CheckSniffSubratingSent(kConnectionHandle));

  // Enable sniff offload manager again. Should call Start(), ResetTimer(), and
  // send Sniff Subrating.
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE));
  EXPECT_TRUE(CheckSniffSubratingSent(kConnectionHandle));
  EXPECT_TRUE(NoErrors());

  // Inactivity timer should be running, so advancing time should enter Sniff
  // Mode.
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(kConnectionHandle));
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, PreferActiveFromPending) {
  EXPECT_EQ(Simulate(ConnectionComplete(kConnectionHandle)),
            kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE));

  // Send Android's "Prefer active" parameters (sniff_max_interval = 1 with zero
  // intervals/attempts/timeouts).
  EXPECT_EQ(
      Simulate(WriteSniffOffloadParameters(kConnectionHandle,
                                           {.sniff_max_interval = 1,
                                            .sniff_min_interval = 0,
                                            .sniff_attempts = 0,
                                            .sniff_timeout = 0,
                                            .link_inactivity_timeout = 0})),
      kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));

  // Unlike Push Active, Prefer Active does not immediately send Exit Sniff
  // Mode, nor does it send Sniff Subrating or start the inactivity timer.
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  // Timer should be stopped, so advancing time should not send Sniff Mode.
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, PreferActiveFromControlStarted) {
  EXPECT_EQ(Simulate(ConnectionComplete(kConnectionHandle)),
            kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE));

  // Send normal parameters.
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(kConnectionHandle)),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));
  EXPECT_TRUE(CheckSniffSubratingSent(kConnectionHandle));

  // Send Android's "Prefer active" parameters (as sent when all profiles
  // close).
  EXPECT_EQ(
      Simulate(WriteSniffOffloadParameters(kConnectionHandle,
                                           {.sniff_max_interval = 1,
                                            .sniff_min_interval = 0,
                                            .sniff_attempts = 0,
                                            .sniff_timeout = 0,
                                            .link_inactivity_timeout = 0})),
      kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));

  // Should stop the inactivity timer without sending Exit Sniff Mode or Sniff
  // Mode.
  EXPECT_TRUE(packets_to_controller().empty());
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  // If the link enters Sniff mode (e.g. requested by remote peer), ACL activity
  // in Prefer Active mode should still trigger Exit Sniff Mode.
  EXPECT_EQ(Simulate(ModeChangeEvent(kConnectionHandle,
                                     emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);
  SimulateAclActivity(kConnectionHandle, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(kConnectionHandle));
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, TransitionFromPreferActiveToControlStarted) {
  EXPECT_EQ(Simulate(ConnectionComplete(kConnectionHandle)),
            kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE));

  // Enter Prefer Active mode.
  EXPECT_EQ(
      Simulate(WriteSniffOffloadParameters(kConnectionHandle,
                                           {.sniff_max_interval = 1,
                                            .sniff_min_interval = 0,
                                            .sniff_attempts = 0,
                                            .sniff_timeout = 0,
                                            .link_inactivity_timeout = 0})),
      kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));
  EXPECT_TRUE(packets_to_controller().empty());

  // Transition to Control Started with normal parameters.
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(kConnectionHandle)),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));
  EXPECT_TRUE(CheckSniffSubratingSent(kConnectionHandle));
  EXPECT_TRUE(NoErrors());

  // Timer should be started, so advancing time should send Sniff Mode.
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(kConnectionHandle));
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, ErrorCannotAllocateConnection) {
  WithTestAllocator([](auto& allocator) { allocator.Exhaust(); });
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(
      PopLastError(),
      Error({ErrorReason::kCannotAllocateConnection, ConnectionHandle{0x123}}));
}

TEST_F(SniffOffloadManagerTest, ErrorCannotAllocateBuffer) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  WithTestAllocator([](auto& allocator) { allocator.Exhaust(); });
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_EQ(PopLastError(),
            Error({ErrorReason::kCannotAllocateBuffer, std::nullopt}));
  EXPECT_FALSE(CheckCommandCompleteEventSent());

  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_EQ(PopLastError(),
            Error({ErrorReason::kCannotAllocateBuffer, std::nullopt}));
  EXPECT_FALSE(CheckCommandCompleteEventSent());
  EXPECT_EQ(
      PopLastError(),
      Error({ErrorReason::kCannotAllocateBuffer, ConnectionHandle{0x123}}));
  EXPECT_FALSE(CheckSniffSubratingSent());

  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);

  EXPECT_EQ(
      PopLastError(),
      Error({ErrorReason::kCannotAllocateBuffer, ConnectionHandle{0x123}}));
  EXPECT_FALSE(CheckSniffModeSent());

  EXPECT_TRUE(NoErrors());
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(packets_to_host().empty());
}

TEST_F(SniffOffloadManagerTest, ErrorConnectionAlreadyExists) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_TRUE(NoErrors());
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(
      PopLastError(),
      Error({ErrorReason::kConnectionAlreadyExists, ConnectionHandle{0x123}}));

  EXPECT_TRUE(NoErrors());
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(packets_to_host().empty());
}

TEST_F(SniffOffloadManagerTest, ErrorConnectionNotFound) {
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kRx);
  EXPECT_EQ(PopLastError(),
            Error({ErrorReason::kConnectionNotFound, ConnectionHandle{0x123}}));

  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x456)), kInterceptResume);
  EXPECT_EQ(PopLastError(),
            Error({ErrorReason::kConnectionNotFound, ConnectionHandle{0x456}}));
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::UNKNOWN_CONNECTION_ID));

  EXPECT_EQ(Simulate(DisconnectionComplete(0x555)), kPassthroughResume);
  EXPECT_EQ(PopLastError(),
            Error({ErrorReason::kConnectionNotFound, ConnectionHandle{0x555}}));

  EXPECT_EQ(Simulate(ModeChangeEvent(0x333)), kPassthroughResume);
  EXPECT_EQ(PopLastError(),
            Error({ErrorReason::kConnectionNotFound, ConnectionHandle{0x333}}));

  EXPECT_TRUE(NoErrors());
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(packets_to_host().empty());
}

TEST_F(SniffOffloadManagerTest, ErrorInvalidPacket) {
  constexpr size_t kWriteSniffOffloadEnableSize = vendor::android_hci::
      WriteSniffOffloadEnableCommand::IntrinsicSizeInBytes();
  constexpr size_t kWriteSniffOffloadParametersSize = vendor::android_hci::
      WriteSniffOffloadParametersCommand::IntrinsicSizeInBytes();
  constexpr size_t kSniffModeSize =
      emboss::SniffModeCommand::IntrinsicSizeInBytes();
  constexpr size_t kExitSniffModeSize =
      emboss::ExitSniffModeCommand::IntrinsicSizeInBytes();

  EXPECT_EQ(SimulateCommand(MakeZeroBuffer(),
                            CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE),
            kInterceptResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::INVALID_HCI_COMMAND_PARAMETERS));
  EXPECT_EQ(SimulateCommand(MakeZeroBuffer(kWriteSniffOffloadEnableSize),
                            CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE),
            kInterceptResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::INVALID_HCI_COMMAND_PARAMETERS));

  EXPECT_EQ(
      SimulateCommand(MakeZeroBuffer(),
                      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS),
      kInterceptResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::INVALID_HCI_COMMAND_PARAMETERS));
  EXPECT_EQ(
      SimulateCommand(MakeZeroBuffer(kWriteSniffOffloadParametersSize),
                      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS),
      kInterceptResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::INVALID_HCI_COMMAND_PARAMETERS));

  EXPECT_EQ(SimulateCommand(MakeZeroBuffer(), CommandOpcode::SNIFF_MODE),
            kPassthroughResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));
  EXPECT_EQ(SimulateCommand(MakeZeroBuffer(kSniffModeSize),
                            CommandOpcode::SNIFF_MODE),
            kPassthroughResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));

  EXPECT_EQ(SimulateCommand(MakeZeroBuffer(), CommandOpcode::EXIT_SNIFF_MODE),
            kPassthroughResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));
  EXPECT_EQ(SimulateCommand(MakeZeroBuffer(kExitSniffModeSize),
                            CommandOpcode::EXIT_SNIFF_MODE),
            kPassthroughResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));

  EXPECT_TRUE(NoErrors());
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(packets_to_host().empty());

  constexpr size_t kModeChangeEventSize =
      emboss::ModeChangeEvent::IntrinsicSizeInBytes();
  constexpr size_t kConnectionCompleteEventSize =
      emboss::ConnectionCompleteEvent::IntrinsicSizeInBytes();
  constexpr size_t kDisconnectionCompleteEventSize =
      emboss::DisconnectionCompleteEvent::IntrinsicSizeInBytes();
  constexpr size_t kSniffSubratingEventSize =
      emboss::EventHeader::IntrinsicSizeInBytes();
  constexpr size_t kCommandCompleteEventSize =
      emboss::CommandCompleteEvent::IntrinsicSizeInBytes();

  EXPECT_EQ(SimulateEvent(MakeZeroBuffer(), EventCode::MODE_CHANGE),
            kPassthroughResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));
  EXPECT_EQ(SimulateEvent(MakeZeroBuffer(kModeChangeEventSize),
                          EventCode::MODE_CHANGE),
            kPassthroughResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));

  EXPECT_EQ(SimulateEvent(MakeZeroBuffer(), EventCode::CONNECTION_COMPLETE),
            kPassthroughResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));
  EXPECT_EQ(SimulateEvent(MakeZeroBuffer(kConnectionCompleteEventSize),
                          EventCode::CONNECTION_COMPLETE),
            kPassthroughResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));

  EXPECT_EQ(SimulateEvent(MakeZeroBuffer(), EventCode::DISCONNECTION_COMPLETE),
            kPassthroughResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));
  EXPECT_EQ(SimulateEvent(MakeZeroBuffer(kDisconnectionCompleteEventSize),
                          EventCode::DISCONNECTION_COMPLETE),
            kPassthroughResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));

  EXPECT_EQ(SimulateEvent(MakeZeroBuffer(), EventCode::SNIFF_SUBRATING),
            kPassthroughResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));
  EXPECT_EQ(SimulateEvent(MakeZeroBuffer(kSniffSubratingEventSize),
                          EventCode::SNIFF_SUBRATING),
            kPassthroughResume);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));

  EXPECT_EQ(SimulateEvent(MakeZeroBuffer(), EventCode::COMMAND_COMPLETE),
            HandlerAction{});
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));

  EXPECT_EQ(Simulate(MakeLeGetVendorCapabilitiesCommandCompleteEvent(
                kCommandCompleteEventSize)),
            HandlerAction{});
  EXPECT_TRUE(NoErrors());

  EXPECT_TRUE(NoErrors());
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(packets_to_host().empty());

  SimulateAclActivity(0, SniffOffloadManager::Direction::kRx, false);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));
  SimulateAclActivity(0, SniffOffloadManager::Direction::kTx, false);
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));

  EXPECT_TRUE(NoErrors());
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(packets_to_host().empty());
}

TEST_F(SniffOffloadManagerTest, ErrorSendCommandFailed) {
  MakeSniffOffloadWithHandlers([](auto&&, auto) { return Status::Internal(); },
                               MakeDefaultSendEvent(),
                               MakeDefaultOnError());

  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_EQ(PopLastError(),
            Error({ErrorReason::kSendCommandFailed, std::nullopt}));
}

TEST_F(SniffOffloadManagerTest, ErrorSendEventFailed) {
  MakeSniffOffloadWithHandlers(
      MakeDefaultSendCommand(),
      [](auto&&) { return Status::Internal(); },
      MakeDefaultOnError());

  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_FALSE(CheckCommandCompleteEventSent());
  EXPECT_EQ(PopLastError(),
            Error({ErrorReason::kSendEventFailed, std::nullopt}));
}

TEST_F(SniffOffloadManagerTest, ErrorWithoutHandler) {
  MakeSniffOffloadWithHandlers(
      MakeDefaultSendCommand(), MakeDefaultSendEvent(), /*on_error=*/nullptr);

  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE));

  // Trigger errors on both the ACL and event paths.
  SimulateAclActivity(0x456, SniffOffloadManager::Direction::kRx);
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);

  // Errors without a handler are ignored, so sniff offload stays enabled.
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x123));

  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(packets_to_host().empty());
}

TEST_F(SniffOffloadManagerTest, ProcessCommandStatus) {
  EXPECT_EQ(SimulateCommandStatus(MakeZeroBuffer()), Status::InvalidArgument());
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kInvalidPacket, std::nullopt}));
  EXPECT_EQ(SimulateCommandStatus(MakeCommandStatus(
                CommandOpcode::INQUIRY, emboss::StatusCode::SUCCESS)),
            Status::FailedPrecondition());

  EXPECT_TRUE(NoErrors());

  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  EXPECT_EQ(SimulateCommandStatus(MakeCommandStatus(
                CommandOpcode::SNIFF_SUBRATING, emboss::StatusCode::SUCCESS)),
            OkStatus());

  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);

  EXPECT_TRUE(CheckSniffModeSent());
  EXPECT_TRUE(NoErrors());

  for (size_t retry = 0; retry < kMaxTransitionRetries; ++retry) {
    const auto backoff = kRetryBackoffBase * (1u << retry);
    EXPECT_EQ(SimulateCommandStatus(
                  MakeCommandStatus(CommandOpcode::SNIFF_MODE,
                                    emboss::StatusCode::UNKNOWN_CONNECTION_ID)),
              OkStatus());
    EXPECT_TRUE(packets_to_controller().empty());

    AdvanceTime(backoff / 2);
    EXPECT_TRUE(packets_to_controller().empty());

    AdvanceTime(backoff / 2 + kTick);
    EXPECT_TRUE(CheckSniffModeSent(0x123));
    EXPECT_TRUE(NoErrors());
  }

  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::SNIFF_MODE,
                                  emboss::StatusCode::UNKNOWN_CONNECTION_ID)),
            OkStatus());
  EXPECT_EQ(
      PopLastError(),
      Error({ErrorReason::kCommandStatusFailed, ConnectionHandle{0x123}}));

  EXPECT_TRUE(NoErrors());
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(packets_to_host().empty());

  // After all retries fail in TransitionActiveToSniff, state is reset to Active
  // and the idle timer is started; when it expires, ConnectionFsm attempts to
  // transition to sniff mode again.
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x123));
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest,
       ProcessCommandStatusExitSniffModeRetriesAndFailsAfterMaxRetries) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x123));

  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_TRUE(NoErrors());

  for (size_t retry = 0; retry < kMaxTransitionRetries; ++retry) {
    const auto backoff = kRetryBackoffBase * (1u << retry);
    EXPECT_EQ(SimulateCommandStatus(
                  MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                    emboss::StatusCode::COMMAND_DISALLOWED)),
              OkStatus());
    EXPECT_TRUE(packets_to_controller().empty());

    AdvanceTime(backoff / 2);
    EXPECT_TRUE(packets_to_controller().empty());

    AdvanceTime(backoff / 2 + kTick);
    EXPECT_TRUE(CheckSniffExitSent(0x123));
    EXPECT_TRUE(NoErrors());
  }

  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  EXPECT_FALSE(CheckSniffExitSent(0x123));
  EXPECT_EQ(
      PopLastError(),
      Error({ErrorReason::kCommandStatusFailed, ConnectionHandle{0x123}}));
  EXPECT_TRUE(NoErrors());

  // After all retries fail in TransitionSniffToActive, state is reset to Sniff;
  // the next AclActivity attempts to transition to Active again.
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, ModeChangeCancelsPendingRetryTimers) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x123));

  // Trigger TransitionActiveToSniff and fail CommandStatus to start retry
  // timer.
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x123));
  EXPECT_EQ(
      SimulateCommandStatus(MakeCommandStatus(
          CommandOpcode::SNIFF_MODE, emboss::StatusCode::COMMAND_DISALLOWED)),
      OkStatus());
  EXPECT_TRUE(packets_to_controller().empty());

  // ModeChange(SNIFF) before retry backoff expires cancels the retry timer.
  AdvanceTime(kRetryBackoffBase / 2);
  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);
  AdvanceTime(kRetryBackoffBase + kTick);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  // Trigger TransitionSniffToActive and fail CommandStatus to start retry
  // timer.
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  EXPECT_TRUE(packets_to_controller().empty());

  // ModeChange(ACTIVE) before retry backoff expires cancels the retry timer.
  AdvanceTime(kRetryBackoffBase / 2);
  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::ACTIVE)),
            kPassthroughResume);
  AdvanceTime(kRetryBackoffBase + kTick);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest,
       AclActivityCancelsPendingTransitionActiveToSniffRetryTimer) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x123));

  // Trigger TransitionActiveToSniff and fail CommandStatus to start retry
  // timer.
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x123));
  EXPECT_EQ(
      SimulateCommandStatus(MakeCommandStatus(
          CommandOpcode::SNIFF_MODE, emboss::StatusCode::COMMAND_DISALLOWED)),
      OkStatus());
  EXPECT_TRUE(packets_to_controller().empty());

  // AclActivity before retry backoff expires cancels the retry timer, resets
  // the state to Active (no ExitSniffMode sent), and starts the idle timer.
  AdvanceTime(kRetryBackoffBase / 2);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(packets_to_controller().empty());

  // After the original retry backoff expires, no retry for SniffMode should be
  // sent.
  AdvanceTime(kRetryBackoffBase / 2 + kTick);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  // When the newly started idle timer expires, SniffMode is sent again.
  AdvanceTime(kDefaultLinkInactivityTimeout - kRetryBackoffBase / 2);
  EXPECT_TRUE(CheckSniffModeSent(0x123));
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest,
       ExitSniffModeRetryAbortsWhenLinkInactivityTimeoutElapsed) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x123));

  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);

  // Trigger TransitionSniffToActive via ACL activity.
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(0x123));

  // First failure happens before link_inactivity_timeout elapses -> schedules
  // retry 1.
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  AdvanceTime(kRetryBackoffBase + kTick);
  EXPECT_TRUE(CheckSniffExitSent(0x123));

  // Advance past link_inactivity_timeout since the last AclActivity before the
  // second CommandStatus failure arrives.
  AdvanceTime(kDefaultLinkInactivityTimeout);
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  EXPECT_TRUE(NoErrors());

  // No retry should be scheduled because link_inactivity_timeout elapsed.
  AdvanceTime(kRetryBackoffBase * 2 + kTick);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  // State was set back to Sniff, so new AclActivity attempts ExitSniffMode
  // again.
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest,
       ProcessCommandStatusIgnoresFailureWhenModeAlreadyChanged) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x123));

  // Transition Active -> Sniff, then ModeChange(SNIFF) arrives before
  // CommandStatus(SNIFF_MODE) failure.
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x123));
  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);
  EXPECT_EQ(
      SimulateCommandStatus(MakeCommandStatus(
          CommandOpcode::SNIFF_MODE, emboss::StatusCode::COMMAND_DISALLOWED)),
      OkStatus());
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  // Transition Sniff -> Active, then ModeChange(ACTIVE) arrives before
  // CommandStatus(EXIT_SNIFF_MODE) failure.
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::ACTIVE)),
            kPassthroughResume);
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  // Transition Active -> Sniff, then AclActivity arrives while SniffMode is in
  // flight (transitioning to TransitionSniffToActive), before
  // CommandStatus(SNIFF_MODE) failure arrives.
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x123));
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_EQ(
      SimulateCommandStatus(MakeCommandStatus(
          CommandOpcode::SNIFF_MODE, emboss::StatusCode::COMMAND_DISALLOWED)),
      OkStatus());
  EXPECT_EQ(SimulateCommandStatus(MakeCommandStatus(
                CommandOpcode::EXIT_SNIFF_MODE, emboss::StatusCode::SUCCESS)),
            OkStatus());
  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::ACTIVE)),
            kPassthroughResume);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  // Transition Active -> Sniff, then connection disconnects before
  // CommandStatus(SNIFF_MODE) failure arrives.
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x123));
  EXPECT_EQ(Simulate(DisconnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::SNIFF_MODE,
                                  emboss::StatusCode::UNKNOWN_CONNECTION_ID)),
            OkStatus());
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest,
       ProcessCommandStatusExitSniffModeRetriesInPreferActiveAndPushActive) {
  struct {
    SniffOffloadManager::SendCommandFunc send_command;
    bool fail_send_command = false;
  } ctx{MakeDefaultSendCommand()};
  MakeSniffOffloadWithHandlers(
      [&ctx](MultiBuf::Instance&& buf,
             SniffOffloadManager::CompletionEvent completion) -> Status {
        if (ctx.fail_send_command) {
          return Status::Unavailable();
        }
        return ctx.send_command(std::move(buf), completion);
      },
      MakeDefaultSendEvent(),
      MakeDefaultOnError());

  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(
      Simulate(WriteSniffOffloadParameters(
          0x123, {.sniff_max_interval = 1, .link_inactivity_timeout = 0})),
      kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);

  // If SendExitSniffMode fails synchronously, connection_mode_ reverts to Sniff
  // so subsequent ACL activity retries ExitSniffMode.
  ctx.fail_send_command = true;
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_EQ(PopLastError(),
            Error({ErrorReason::kSendCommandFailed, ConnectionHandle{0x123}}));
  ctx.fail_send_command = false;

  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_TRUE(NoErrors());

  // Advance time past link_inactivity_timeout (0ms) before CommandStatus
  // arrives; kPreferActive must still retry rather than checking
  // link_inactivity_timeout.
  AdvanceTime(std::chrono::milliseconds(10));
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  EXPECT_TRUE(packets_to_controller().empty());

  AdvanceTime(kRetryBackoffBase + kTick);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_EQ(SimulateCommandStatus(MakeCommandStatus(
                CommandOpcode::EXIT_SNIFF_MODE, emboss::StatusCode::SUCCESS)),
            OkStatus());
  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::ACTIVE)),
            kPassthroughResume);
  EXPECT_TRUE(NoErrors());

  // Switching from kControlStarted to kPreferActive while a
  // TransitionSniffToActive retry timer is pending must not deregister the
  // retry timer task.
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());

  EXPECT_EQ(
      Simulate(WriteSniffOffloadParameters(
          0x123, {.sniff_max_interval = 1, .link_inactivity_timeout = 0})),
      kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));

  AdvanceTime(kRetryBackoffBase + kTick);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_EQ(SimulateCommandStatus(MakeCommandStatus(
                CommandOpcode::EXIT_SNIFF_MODE, emboss::StatusCode::SUCCESS)),
            OkStatus());
  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);

  // Entering kPushActive while in Sniff mode transitions to
  // TransitionSniffToActive and retries if ExitSniffMode fails.
  EXPECT_EQ(
      Simulate(WriteSniffOffloadParameters(
          0x123, {.sniff_max_interval = 0, .link_inactivity_timeout = 0})),
      kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  AdvanceTime(std::chrono::milliseconds(10));
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  AdvanceTime(kRetryBackoffBase + kTick);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest,
       DisableWhileRetryPendingRevertsModeWithoutSendingCommand) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x123));

  // Trigger TransitionActiveToSniff and fail CommandStatus to start retry
  // timer.
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x123));
  EXPECT_EQ(
      SimulateCommandStatus(MakeCommandStatus(
          CommandOpcode::SNIFF_MODE, emboss::StatusCode::COMMAND_DISALLOWED)),
      OkStatus());

  // Disable sniff offload before the retry timer expires.
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(false)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));

  // Advancing past the retry backoff must not crash or send SniffMode, and
  // reverts connection_mode_ to Active.
  AdvanceTime(kRetryBackoffBase + kTick);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  // Re-enable and transition to Sniff, then trigger TransitionSniffToActive and
  // fail CommandStatus to start retry timer.
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());

  // Disable sniff offload before the retry timer expires.
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(false)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));

  // Advancing past the retry backoff must not crash or send ExitSniffMode, and
  // reverts connection_mode_ to Sniff.
  AdvanceTime(kRetryBackoffBase + kTick);
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, ProcessCommandStatusFifoQueue) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(ConnectionComplete(0x456)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE,
      emboss::StatusCode::SUCCESS));

  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x123));

  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x456)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x456));

  EXPECT_EQ(Simulate(ModeChangeEvent(0x123, emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);
  EXPECT_EQ(Simulate(ModeChangeEvent(0x456, emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);

  // Both connections are in Sniff mode. Simulate ACL TX activity on 0x123
  // first, then 0x456.
  SimulateAclActivity(0x123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(0x123));

  SimulateAclActivity(0x456, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(0x456));

  // Sending SniffSubrating (kCommandComplete) while commands are in flight must
  // not use or corrupt the pending_commands_ queue.
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x456)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x456));

  // The queue has [0x123, 0x456].
  // The first CommandStatus arrives for 0x123 with a failure
  // (COMMAND_DISALLOWED), scheduling a retry for 0x123.
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  // 10ms later, the second CommandStatus arrives for 0x456 with a failure
  // (COMMAND_DISALLOWED), scheduling a retry for 0x456.
  // Now both ConnectionFsms have retries pending at the same time.
  constexpr auto kStaggerDelay = std::chrono::milliseconds(10);
  AdvanceTime(kStaggerDelay);
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  // Sending SniffSubrating while multiple retries are pending also does not use
  // the queue.
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x123));

  // Advance to kRetryBackoffBase + kTick for 0x123: 0x123's retry fires first.
  AdvanceTime(kRetryBackoffBase - kStaggerDelay + kTick);
  EXPECT_TRUE(CheckSniffExitSent(0x123));
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  // Advance kStaggerDelay (kRetryBackoffBase + kTick total for 0x456): 0x456's
  // retry fires second.
  AdvanceTime(kStaggerDelay);
  EXPECT_TRUE(CheckSniffExitSent(0x456));
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  // The queue now has [0x123, 0x456] from the two retries.
  // First CommandStatus (for 0x123) succeeds; second CommandStatus (for 0x456)
  // fails and schedules retry 2 (kRetryBackoffBase * 2) for 0x456.
  EXPECT_EQ(SimulateCommandStatus(MakeCommandStatus(
                CommandOpcode::EXIT_SNIFF_MODE, emboss::StatusCode::SUCCESS)),
            OkStatus());
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  EXPECT_TRUE(packets_to_controller().empty());
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kRetryBackoffBase * 2 + kTick);
  EXPECT_TRUE(CheckSniffExitSent(0x456));
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, ProcessLeGetVendorCapabilities) {
  static constexpr size_t v0_55_size =
      vendor::android_hci::LEGetVendorCapabilitiesCommandCompleteEventView::
          version_0_55_size()
              .Read();
  static constexpr size_t v0_95_size =
      vendor::android_hci::LEGetVendorCapabilitiesCommandCompleteEventView::
          version_0_95_size()
              .Read();
  static constexpr size_t v1_05_size =
      vendor::android_hci::LEGetVendorCapabilitiesCommandCompleteEventView::
          version_1_05_size()
              .Read();

  // Test with version 0.55 size
  {
    auto event = MakeLeGetVendorCapabilitiesCommandCompleteEvent(v0_55_size);
    EXPECT_EQ(sniff_offload_manager().ProcessEvent(event.buf, event.event_code),
              kPassthroughResume);
    EXPECT_TRUE(NoErrors());
    EXPECT_TRUE(packets_to_host().empty());
    EXPECT_TRUE(CheckLeGetVendorCapabilitiesCommandCompleteEvent(
        event.buf,
        emboss::StatusCode::SUCCESS,
        vendor::android_hci::Capability::CAPABLE,
        1,
        5));
  }

  // Test with version 0.95 size (0.95 overridden to 1.05)
  {
    auto event = MakeLeGetVendorCapabilitiesCommandCompleteEvent(
        v0_95_size, emboss::StatusCode::SUCCESS, 0, 95);
    EXPECT_EQ(sniff_offload_manager().ProcessEvent(event.buf, event.event_code),
              kPassthroughResume);
    EXPECT_TRUE(NoErrors());
    EXPECT_TRUE(packets_to_host().empty());
    EXPECT_TRUE(CheckLeGetVendorCapabilitiesCommandCompleteEvent(
        event.buf,
        emboss::StatusCode::SUCCESS,
        vendor::android_hci::Capability::CAPABLE,
        1,
        5));
  }

  // Test with version 1.05 size but version 1.04 reported (overridden to 1.05)
  {
    auto event = MakeLeGetVendorCapabilitiesCommandCompleteEvent(
        v1_05_size, emboss::StatusCode::SUCCESS, 1, 4);
    EXPECT_EQ(sniff_offload_manager().ProcessEvent(event.buf, event.event_code),
              kPassthroughResume);
    EXPECT_TRUE(NoErrors());
    EXPECT_TRUE(packets_to_host().empty());
    EXPECT_TRUE(CheckLeGetVendorCapabilitiesCommandCompleteEvent(
        event.buf,
        emboss::StatusCode::SUCCESS,
        vendor::android_hci::Capability::CAPABLE,
        1,
        5));
  }

  // Test with version 1.05 size and version 1.05 reported (not overridden)
  {
    auto event = MakeLeGetVendorCapabilitiesCommandCompleteEvent(
        v1_05_size, emboss::StatusCode::SUCCESS, 1, 5);
    EXPECT_EQ(sniff_offload_manager().ProcessEvent(event.buf, event.event_code),
              kPassthroughResume);
    EXPECT_TRUE(NoErrors());
    EXPECT_TRUE(packets_to_host().empty());
    EXPECT_TRUE(CheckLeGetVendorCapabilitiesCommandCompleteEvent(
        event.buf,
        emboss::StatusCode::SUCCESS,
        vendor::android_hci::Capability::CAPABLE,
        1,
        5));
  }

  // Test with version 1.05 size and version 1.06 reported (not overridden)
  {
    auto event = MakeLeGetVendorCapabilitiesCommandCompleteEvent(
        v1_05_size, emboss::StatusCode::SUCCESS, 1, 6);
    EXPECT_EQ(sniff_offload_manager().ProcessEvent(event.buf, event.event_code),
              kPassthroughResume);
    EXPECT_TRUE(NoErrors());
    EXPECT_TRUE(packets_to_host().empty());
    EXPECT_TRUE(CheckLeGetVendorCapabilitiesCommandCompleteEvent(
        event.buf,
        emboss::StatusCode::SUCCESS,
        vendor::android_hci::Capability::CAPABLE,
        1,
        6));
  }

  // Test with version 1.05 size and version 2.0 reported (not overridden)
  {
    auto event = MakeLeGetVendorCapabilitiesCommandCompleteEvent(
        v1_05_size, emboss::StatusCode::SUCCESS, 2, 0);
    EXPECT_EQ(sniff_offload_manager().ProcessEvent(event.buf, event.event_code),
              kPassthroughResume);
    EXPECT_TRUE(NoErrors());
    EXPECT_TRUE(packets_to_host().empty());
    EXPECT_TRUE(CheckLeGetVendorCapabilitiesCommandCompleteEvent(
        event.buf,
        emboss::StatusCode::SUCCESS,
        vendor::android_hci::Capability::CAPABLE,
        2,
        0));
  }

  // Test with UNKNOWN_COMMAND status
  {
    constexpr size_t short_size = 6;
    auto event = MakeLeGetVendorCapabilitiesCommandCompleteEvent(
        short_size, emboss::StatusCode::UNKNOWN_COMMAND);
    EXPECT_EQ(sniff_offload_manager().ProcessEvent(event.buf, event.event_code),
              kPassthroughResume);
    EXPECT_TRUE(NoErrors());
    EXPECT_TRUE(packets_to_host().empty());
    EXPECT_TRUE(CheckLeGetVendorCapabilitiesCommandCompleteEvent(
        event.buf,
        emboss::StatusCode::SUCCESS,
        vendor::android_hci::Capability::CAPABLE,
        1,
        5));
  }

  // Test with HARDWARE_FAILURE status
  {
    auto event = MakeLeGetVendorCapabilitiesCommandCompleteEvent(
        v1_05_size, emboss::StatusCode::HARDWARE_FAILURE);
    EXPECT_EQ(sniff_offload_manager().ProcessEvent(event.buf, event.event_code),
              HandlerAction{});
    EXPECT_TRUE(NoErrors());
    EXPECT_TRUE(packets_to_host().empty());
  }
}

TEST_F(SniffOffloadManagerTest, Reset) {
  EXPECT_EQ(Simulate(ConnectionComplete(0x123)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x123));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout / 2);

  sniff_offload_manager().Reset();

  EXPECT_EQ(Simulate(ModeChangeEvent(0x123)), kPassthroughResume);
  EXPECT_EQ(PopLastError(),
            Error({ErrorReason::kConnectionNotFound, ConnectionHandle{0x123}}));

  // The previous connection's timer should have been canceled, so no SniffMode
  // command should be sent.
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_FALSE(CheckSniffModeSent());

  // Confirm that a new connection works after the reset.
  EXPECT_EQ(Simulate(ConnectionComplete(0x456)), kPassthroughResume);
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE));
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x456)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x456));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x456));
  EXPECT_TRUE(NoErrors());
}

// Verify that sending ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS without a prior
// ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE does not crash the proxy (which would
// otherwise happen if SendSniffSubrating() is called when not enabled), does
// not emit SNIFF_SUBRATING while disabled, and starts offload properly when
// subsequently enabled.
TEST_F(SniffOffloadManagerTest, ParametersWithoutEnableDoesNotCrash) {
  EXPECT_EQ(Simulate(ConnectionComplete(kConnectionHandle)),
            kPassthroughResume);
  EXPECT_TRUE(NoErrors());

  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(kConnectionHandle)),
            kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS));
  EXPECT_FALSE(CheckSniffSubratingSent(kConnectionHandle));
  EXPECT_TRUE(NoErrors());

  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE));
  EXPECT_TRUE(CheckSniffSubratingSent(kConnectionHandle));
  EXPECT_TRUE(NoErrors());

  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(kConnectionHandle));
  EXPECT_TRUE(NoErrors());
}

#if PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY

constexpr auto kCustomLinkInactivityTimeout = std::chrono::milliseconds(100);

TEST_F(SniffOffloadManagerTest, StateUpdateOnDisconnectionComplete) {
  struct Context {
    int callback_count = 0;
    SniffSnapshot last_snapshot;
  } ctx;

  SniffStateUpdateCallback callback = [&ctx](const SniffStateUpdate& update) {
    ++ctx.callback_count;
    PW_TEST_EXPECT_OK(ctx.last_snapshot.ApplyStateUpdate(update));
  };

  MakeSniffOffloadWithHandlers(MakeDefaultSendCommand(),
                               MakeDefaultSendEvent(),
                               MakeDefaultOnError(),
                               std::move(callback));

  EXPECT_EQ(Simulate(ConnectionComplete(0x0123)), kPassthroughResume);
  EXPECT_EQ(Simulate(ConnectionComplete(0x0456)), kPassthroughResume);
  EXPECT_EQ(ctx.callback_count, 2);
  ASSERT_EQ(ctx.last_snapshot.connections.size(), 2u);

  // Remove first connection
  EXPECT_EQ(Simulate(DisconnectionComplete(0x0123)), kPassthroughResume);
  EXPECT_EQ(ctx.callback_count, 3);
  ASSERT_EQ(ctx.last_snapshot.connections.size(), 1u);
  EXPECT_EQ(ctx.last_snapshot.connections[0].connection_handle, 0x0456);

  // Remove second connection
  EXPECT_EQ(Simulate(DisconnectionComplete(0x0456)), kPassthroughResume);
  EXPECT_EQ(ctx.callback_count, 4);
  EXPECT_TRUE(ctx.last_snapshot.connections.empty());
}

TEST_F(SniffOffloadManagerTest, StateUpdatePerConnectionSniffSnapshot) {
  struct Context {
    int callback_count = 0;
    SniffSnapshot last_snapshot;
  } ctx;

  SniffStateUpdateCallback callback = [&ctx](const SniffStateUpdate& update) {
    ++ctx.callback_count;
    PW_TEST_EXPECT_OK(ctx.last_snapshot.ApplyStateUpdate(update));
  };

  MakeSniffOffloadWithHandlers(MakeDefaultSendCommand(),
                               MakeDefaultSendEvent(),
                               MakeDefaultOnError(),
                               std::move(callback));

  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(
                /*enable=*/true,
                /*suppress_mode_change_event=*/true,
                /*suppress_sniff_subrating=*/false)),
            kInterceptResume);

  EXPECT_EQ(ctx.callback_count, 1);
  EXPECT_TRUE(ctx.last_snapshot.sniff_enabled);

  EXPECT_EQ(Simulate(ConnectionComplete(0x0123)), kPassthroughResume);
  EXPECT_EQ(ctx.callback_count, 2);
  ASSERT_EQ(ctx.last_snapshot.connections.size(), 1u);
  EXPECT_EQ(ctx.last_snapshot.connections[0].connection_handle, 0x0123);

  EXPECT_EQ(Simulate(ConnectionComplete(0x0456)), kPassthroughResume);
  EXPECT_EQ(ctx.callback_count, 3);
  ASSERT_EQ(ctx.last_snapshot.connections.size(), 2u);
  EXPECT_EQ(ctx.last_snapshot.connections[0].connection_handle, 0x0123);
  EXPECT_EQ(ctx.last_snapshot.connections[1].connection_handle, 0x0456);

  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(
                0x0123,
                {.sniff_max_interval = 0x0020,
                 .sniff_min_interval = 0x0010,
                 .sniff_attempts = 0x0004,
                 .sniff_timeout = 0x0008,
                 .link_inactivity_timeout = 100,
                 .subrating_max_latency = 0x0002,
                 .subrating_min_remote_timeout = 0x0001,
                 .subrating_min_local_timeout = 0x0003,
                 .allow_exit_sniff_on_rx = true,
                 .allow_exit_sniff_on_tx = false})),
            kInterceptResume);

  EXPECT_EQ(ctx.callback_count, 4);
  EXPECT_EQ(ctx.last_snapshot.connections.size(), 2u);
  EXPECT_EQ(ctx.last_snapshot.connections[0].connection_handle, 0x0123);
  EXPECT_EQ(ctx.last_snapshot.connections[0].max_interval, 0x0020);
  EXPECT_EQ(ctx.last_snapshot.connections[0].min_interval, 0x0010);
  EXPECT_EQ(ctx.last_snapshot.connections[0].attempt, 0x0004);
  EXPECT_EQ(ctx.last_snapshot.connections[0].timeout, 0x0008);
  EXPECT_EQ(ctx.last_snapshot.connections[0].link_inactivity_timeout, 100);
  EXPECT_EQ(ctx.last_snapshot.connections[0].subrating_max_latency, 0x0002);
  EXPECT_EQ(ctx.last_snapshot.connections[0].subrating_min_remote_timeout,
            0x0001);
  EXPECT_EQ(ctx.last_snapshot.connections[0].subrating_min_local_timeout,
            0x0003);
  EXPECT_TRUE(ctx.last_snapshot.connections[0].allow_exit_sniff_on_rx);
  EXPECT_FALSE(ctx.last_snapshot.connections[0].allow_exit_sniff_on_tx);

  // Confirm that the other connection (0x0456) remained unmutated with default
  // parameters
  EXPECT_EQ(ctx.last_snapshot.connections[1].connection_handle, 0x0456);
  EXPECT_EQ(ctx.last_snapshot.connections[1].max_interval, 0u);
  EXPECT_EQ(ctx.last_snapshot.connections[1].min_interval, 0u);
  EXPECT_EQ(ctx.last_snapshot.connections[1].attempt, 0u);
  EXPECT_EQ(ctx.last_snapshot.connections[1].timeout, 0u);
  EXPECT_EQ(ctx.last_snapshot.connections[1].link_inactivity_timeout, 0u);
  EXPECT_EQ(ctx.last_snapshot.connections[1].subrating_max_latency, 0u);
  EXPECT_EQ(ctx.last_snapshot.connections[1].subrating_min_remote_timeout, 0u);
  EXPECT_EQ(ctx.last_snapshot.connections[1].subrating_min_local_timeout, 0u);
  EXPECT_FALSE(ctx.last_snapshot.connections[1].allow_exit_sniff_on_rx);
  EXPECT_FALSE(ctx.last_snapshot.connections[1].allow_exit_sniff_on_tx);
}

TEST_F(SniffOffloadManagerTest, SniffSnapshotConnectionUpdate) {
  SniffSnapshot snapshot;
  SniffConnectionSnapshot conn_update;
  conn_update.connection_handle = 0x0123;
  conn_update.max_interval = 0x0020;
  conn_update.min_interval = 0x0010;
  conn_update.attempt = 0x0004;
  conn_update.timeout = 0x0008;
  conn_update.link_inactivity_timeout = 100;
  conn_update.subrating_max_latency = 0x0002;
  conn_update.subrating_min_remote_timeout = 0x0001;
  conn_update.subrating_min_local_timeout = 0x0003;
  conn_update.allow_exit_sniff_on_rx = true;
  conn_update.allow_exit_sniff_on_tx = false;

  PW_TEST_EXPECT_OK(snapshot.Update(conn_update));
  EXPECT_EQ(snapshot.connections.size(), 1u);
  EXPECT_EQ(snapshot.connections[0].connection_handle, 0x0123);
  EXPECT_EQ(snapshot.connections[0].max_interval, 0x0020);
  EXPECT_EQ(snapshot.connections[0].link_inactivity_timeout, 100);

  // In-place update for existing connection
  conn_update.max_interval = 0x0040;
  PW_TEST_EXPECT_OK(snapshot.Update(conn_update));
  EXPECT_EQ(snapshot.connections.size(), 1u);
  EXPECT_EQ(snapshot.connections[0].max_interval, 0x0040);
}

TEST_F(SniffOffloadManagerTest, SniffSnapshotApplyStateUpdate) {
  SniffSnapshot snapshot;
  SniffConnectionSnapshot conn_update;
  conn_update.connection_handle = 0x0123;
  conn_update.max_interval = 0x0020;
  conn_update.min_interval = 0x0010;
  conn_update.attempt = 0x0004;
  conn_update.timeout = 0x0008;

  PW_TEST_EXPECT_OK(snapshot.ApplyStateUpdate(SniffStateUpdate{conn_update}));
  EXPECT_EQ(snapshot.connections.size(), 1u);
  EXPECT_EQ(snapshot.connections[0].connection_handle, 0x0123);
  EXPECT_EQ(snapshot.connections[0].max_interval, 0x0020);

  SniffSnapshot global_update;
  global_update.sniff_enabled = true;
  global_update.subrating_max_latency = 0x0010;
  global_update.subrating_min_remote_timeout = 0x0005;
  global_update.subrating_min_local_timeout = 0x0005;
  global_update.suppress_mode_change_event = true;
  global_update.suppress_sniff_subrating_event = false;

  PW_TEST_EXPECT_OK(snapshot.ApplyStateUpdate(SniffStateUpdate{global_update}));
  EXPECT_TRUE(snapshot.sniff_enabled);
  EXPECT_TRUE(snapshot.suppress_mode_change_event);
}

TEST_F(SniffOffloadManagerTest, AutoSerializeSniffStateOnMutation) {
  struct Context {
    int callback_count = 0;
    SniffSnapshot snapshot;
  } ctx;

  SniffStateUpdateCallback callback = [&ctx](const SniffStateUpdate& update) {
    ++ctx.callback_count;
    PW_TEST_EXPECT_OK(ctx.snapshot.ApplyStateUpdate(update));
  };

  MakeSniffOffloadWithHandlers(MakeDefaultSendCommand(),
                               MakeDefaultSendEvent(),
                               MakeDefaultOnError(),
                               std::move(callback));

  // 1. Connection complete (connection added)
  EXPECT_EQ(Simulate(ConnectionComplete(0x0123)), kPassthroughResume);
  EXPECT_EQ(ctx.callback_count, 1);
  EXPECT_EQ(ctx.snapshot.connections.size(), 1u);
  EXPECT_EQ(ctx.snapshot.connections[0].connection_handle, 0x0123);

  // 2. Enable sniff offload
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(
                /*enable=*/true,
                /*suppress_mode_change_event=*/true,
                /*suppress_sniff_subrating=*/false)),
            kInterceptResume);

  EXPECT_EQ(ctx.callback_count, 2);
  EXPECT_TRUE(ctx.snapshot.sniff_enabled);
  EXPECT_TRUE(ctx.snapshot.suppress_mode_change_event);
  EXPECT_FALSE(ctx.snapshot.suppress_sniff_subrating_event);
  EXPECT_EQ(ctx.snapshot.subrating_max_latency, 0x0002);
  EXPECT_EQ(ctx.snapshot.subrating_min_remote_timeout, 0);
  EXPECT_EQ(ctx.snapshot.subrating_min_local_timeout, 0);

  // 3. Update sniff offload parameters
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x0123,
                                                 {.sniff_max_interval = 0x0020,
                                                  .sniff_min_interval = 0x0010,
                                                  .sniff_attempts = 0x0004,
                                                  .sniff_timeout = 0x0008})),
            kInterceptResume);

  EXPECT_EQ(ctx.callback_count, 3);
  EXPECT_EQ(ctx.snapshot.connections[0].max_interval, 0x0020);

  // 4. Inactivity timeout triggers transition to sniff (no snapshot mutation)
  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_EQ(ctx.callback_count, 3);

  // 5. Controller confirms sniff mode via ModeChangeEvent (no snapshot
  // mutation)
  EXPECT_EQ(Simulate(ModeChangeEvent(0x0123, emboss::AclConnectionMode::SNIFF)),
            kInterceptResume);
  EXPECT_EQ(ctx.callback_count, 3);

  // 6. ACL activity triggers exit sniff transition (no snapshot mutation)
  SimulateAclActivity(0x0123,
                      SniffOffloadManager::Direction::kHostToController);
  EXPECT_EQ(ctx.callback_count, 3);

  // 7. Controller confirms active mode via ModeChangeEvent (no snapshot
  // mutation)
  EXPECT_EQ(
      Simulate(ModeChangeEvent(0x0123, emboss::AclConnectionMode::ACTIVE)),
      kInterceptResume);
  EXPECT_EQ(ctx.callback_count, 3);

  // 8. Disable sniff offload
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(
                /*enable=*/false,
                /*suppress_mode_change_event=*/false,
                /*suppress_sniff_subrating=*/false)),
            kInterceptResume);

  EXPECT_EQ(ctx.callback_count, 4);
  EXPECT_FALSE(ctx.snapshot.sniff_enabled);

  // 9. Disconnection complete (connection removed)
  EXPECT_EQ(Simulate(DisconnectionComplete(0x0123)), kPassthroughResume);
  EXPECT_EQ(ctx.callback_count, 5);
  EXPECT_EQ(ctx.snapshot.connections.size(), 0u);

  // 10. Enable again with suppression flags, then verify Reset() triggers an
  // update.
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(
                /*enable=*/true,
                /*suppress_mode_change_event=*/true,
                /*suppress_sniff_subrating=*/true)),
            kInterceptResume);
  EXPECT_EQ(ctx.callback_count, 6);
  EXPECT_TRUE(ctx.snapshot.sniff_enabled);
  EXPECT_TRUE(ctx.snapshot.suppress_mode_change_event);
  EXPECT_TRUE(ctx.snapshot.suppress_sniff_subrating_event);

  sniff_offload_manager().Reset();

  EXPECT_EQ(ctx.callback_count, 7);
  EXPECT_FALSE(ctx.snapshot.sniff_enabled);
  EXPECT_FALSE(ctx.snapshot.suppress_mode_change_event);
  EXPECT_FALSE(ctx.snapshot.suppress_sniff_subrating_event);
  EXPECT_TRUE(ctx.snapshot.connections.empty());
}

TEST_F(SniffOffloadManagerTest,
       AutoSerializeSniffStateOnMutationDisabledAndPushActive) {
  struct Context {
    int callback_count = 0;
    SniffSnapshot snapshot;
  } ctx;

  SniffStateUpdateCallback callback = [&ctx](const SniffStateUpdate& update) {
    ++ctx.callback_count;
    PW_TEST_EXPECT_OK(ctx.snapshot.ApplyStateUpdate(update));
  };

  MakeSniffOffloadWithHandlers(MakeDefaultSendCommand(),
                               MakeDefaultSendEvent(),
                               MakeDefaultOnError(),
                               std::move(callback));

  EXPECT_EQ(Simulate(ConnectionComplete(0x0123)), kPassthroughResume);
  EXPECT_EQ(ctx.callback_count, 1);

  // Write parameters while disabled (early return path)
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(
                0x0123,
                {.sniff_max_interval = 0x0040, .sniff_min_interval = 0x0020})),
            kInterceptResume);
  EXPECT_EQ(ctx.callback_count, 2);
  EXPECT_EQ(ctx.snapshot.connections[0].max_interval, 0x0040);

  // Enable offload
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_EQ(ctx.callback_count, 3);

  // Write parameters with max_interval = 0 (PushActive early return path)
  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(
                0x0123,
                {.sniff_max_interval = 0x0000, .sniff_min_interval = 0x0000})),
            kInterceptResume);
  EXPECT_EQ(ctx.callback_count, 4);
  EXPECT_EQ(ctx.snapshot.connections[0].max_interval, 0x0000);
}

TEST_F(SniffOffloadManagerTest, RecoverGlobalStateFromSnapshot) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;
  snapshot.subrating_max_latency = 0x0010;
  snapshot.subrating_min_remote_timeout = 0x0005;
  snapshot.subrating_min_local_timeout = 0x0005;
  snapshot.suppress_mode_change_event = true;
  snapshot.suppress_sniff_subrating_event = true;

  struct Context {
    int callback_count = 0;
    SniffSnapshot last_snapshot;
  } ctx;
  ctx.last_snapshot = snapshot;

  MakeSniffOffloadWithHandlers(
      MakeDefaultSendCommand(),
      MakeDefaultSendEvent(),
      MakeDefaultOnError(),
      [&ctx](const SniffStateUpdate& update) {
        ++ctx.callback_count;
        PW_TEST_EXPECT_OK(ctx.last_snapshot.ApplyStateUpdate(update));
      });

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));

  // Verify restored state baseline by disabling offload and verifying callback
  // convergence
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(false)), kInterceptResume);
  EXPECT_EQ(ctx.callback_count, 1);
  EXPECT_FALSE(ctx.last_snapshot.sniff_enabled);
}

TEST_F(SniffOffloadManagerTest, RecoverGlobalStateFromIncompleteSnapshotFails) {
  SniffSnapshot snapshot;
  snapshot.snapshot_incomplete = true;

  EXPECT_EQ(sniff_offload_manager().RecoverFromSnapshot(snapshot),
            Status::DataLoss());
}

TEST_F(SniffOffloadManagerTest, RecoverPerConnectionStateFromSnapshot) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;
  snapshot.subrating_max_latency = 0x0010;
  snapshot.subrating_min_remote_timeout = 0x0005;
  snapshot.subrating_min_local_timeout = 0x0005;

  SniffConnectionSnapshot conn1;
  conn1.connection_handle = 0x0123;
  conn1.max_interval = 0x0020;
  conn1.min_interval = 0x0010;
  conn1.attempt = 0x0004;
  conn1.timeout = 0x0008;
  conn1.link_inactivity_timeout = 100;
  conn1.subrating_max_latency = 0x0002;
  conn1.subrating_min_remote_timeout = 0x0001;
  conn1.subrating_min_local_timeout = 0x0003;
  conn1.allow_exit_sniff_on_rx = true;
  conn1.allow_exit_sniff_on_tx = false;

  SniffConnectionSnapshot conn2;
  conn2.connection_handle = 0x0456;
  conn2.max_interval = 0x0040;
  conn2.min_interval = 0x0020;
  conn2.attempt = 0x0004;
  conn2.timeout = 0x0008;
  conn2.link_inactivity_timeout = 200;
  conn2.subrating_max_latency = 0x0004;
  conn2.subrating_min_remote_timeout = 0x0002;
  conn2.subrating_min_local_timeout = 0x0006;
  conn2.allow_exit_sniff_on_rx = false;
  conn2.allow_exit_sniff_on_tx = true;

  snapshot.connections.push_back(conn1);
  snapshot.connections.push_back(conn2);

  struct Context {
    int callback_count = 0;
    SniffSnapshot last_snapshot;
  } ctx;
  ctx.last_snapshot = snapshot;

  MakeSniffOffloadWithHandlers(
      MakeDefaultSendCommand(),
      MakeDefaultSendEvent(),
      MakeDefaultOnError(),
      [&ctx](const SniffStateUpdate& update) {
        ++ctx.callback_count;
        PW_TEST_EXPECT_OK(ctx.last_snapshot.ApplyStateUpdate(update));
      });

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));

  // Advance time to verify inactivity timeout fires for conn1 (100ms)
  AdvanceTime(kCustomLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x0123));
  EXPECT_FALSE(CheckSniffModeSent(0x0456));

  // Advance time to verify inactivity timeout fires for conn2 (200ms)
  AdvanceTime(kCustomLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x0456));
  EXPECT_TRUE(packets_to_controller().empty());

  // Confirm that upon disconnection of conn1, conn2's recovered parameters
  // remain intact
  EXPECT_EQ(Simulate(DisconnectionComplete(0x0123)), kPassthroughResume);
  EXPECT_EQ(ctx.callback_count, 1);
  ASSERT_EQ(ctx.last_snapshot.connections.size(), 1u);
  EXPECT_EQ(ctx.last_snapshot.connections[0].connection_handle, 0x0456);
  EXPECT_EQ(ctx.last_snapshot.connections[0].max_interval, 0x0040);
  EXPECT_EQ(ctx.last_snapshot.connections[0].min_interval, 0x0020);
  EXPECT_EQ(ctx.last_snapshot.connections[0].attempt, 0x0004);
  EXPECT_EQ(ctx.last_snapshot.connections[0].timeout, 0x0008);
  EXPECT_EQ(ctx.last_snapshot.connections[0].link_inactivity_timeout, 200);
  EXPECT_EQ(ctx.last_snapshot.connections[0].subrating_max_latency, 0x0004);
  EXPECT_EQ(ctx.last_snapshot.connections[0].subrating_min_remote_timeout,
            0x0002);
  EXPECT_EQ(ctx.last_snapshot.connections[0].subrating_min_local_timeout,
            0x0006);
  EXPECT_FALSE(ctx.last_snapshot.connections[0].allow_exit_sniff_on_rx);
  EXPECT_TRUE(ctx.last_snapshot.connections[0].allow_exit_sniff_on_tx);
}

TEST_F(SniffOffloadManagerTest, RecoverPerConnectionStateDisabledSnapshot) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = false;

  SniffConnectionSnapshot conn1;
  conn1.connection_handle = 0x0123;
  conn1.max_interval = 0x0020;
  conn1.min_interval = 0x0010;
  conn1.attempt = 0x0004;
  conn1.timeout = 0x0008;
  conn1.link_inactivity_timeout = 100;
  snapshot.connections.push_back(conn1);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));

  // Advance time: since globally disabled, inactivity timer should not fire
  AdvanceTime(kCustomLinkInactivityTimeout + kTick);
  EXPECT_FALSE(CheckSniffModeSent(0x0123));

  // Enable offload: now it should start controlling, send sniff subrating, and
  // arm the timer
  EXPECT_EQ(Simulate(WriteSniffOffloadEnable(true)), kInterceptResume);
  EXPECT_TRUE(CheckSniffSubratingSent(0x0123));

  AdvanceTime(kCustomLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x0123));
}

TEST_F(SniffOffloadManagerTest, RecoverUnconfiguredConnectionState) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;

  SniffConnectionSnapshot conn1;
  conn1.connection_handle = 0x0123;
  snapshot.connections.push_back(conn1);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));

  // Advance time: unconfigured connection has no timer, so no sniff mode
  // command
  AdvanceTime(kCustomLinkInactivityTimeout + kTick);
  EXPECT_FALSE(CheckSniffModeSent(0x0123));

  // Now configure parameters: it should transition to kControlStarted and send
  // subrating
  EXPECT_EQ(
      Simulate(WriteSniffOffloadParameters(0x0123,
                                           {.sniff_max_interval = 0x0020,
                                            .sniff_min_interval = 0x0010,
                                            .sniff_attempts = 0x0004,
                                            .sniff_timeout = 0x0008,
                                            .link_inactivity_timeout = 100})),
      kInterceptResume);
  EXPECT_TRUE(CheckSniffSubratingSent(0x0123));

  AdvanceTime(kCustomLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x0123));
}

TEST_F(SniffOffloadManagerTest, RecoverPushActiveConnectionState) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;

  SniffConnectionSnapshot conn1;
  conn1.connection_handle = 0x0123;
  conn1.max_interval = 0x0000;  // PushActive
  conn1.min_interval = 0x0000;
  conn1.subrating_max_latency = 0x0002;
  snapshot.connections.push_back(conn1);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));

  // Advance time: PushActive connections do not run inactivity timers
  AdvanceTime(kCustomLinkInactivityTimeout + kTick);
  EXPECT_FALSE(CheckSniffModeSent(0x0123));

  // Transition from PushActive to ControlStarted
  EXPECT_EQ(
      Simulate(WriteSniffOffloadParameters(0x0123,
                                           {.sniff_max_interval = 0x0020,
                                            .sniff_min_interval = 0x0010,
                                            .sniff_attempts = 0x0004,
                                            .sniff_timeout = 0x0008,
                                            .link_inactivity_timeout = 100})),
      kInterceptResume);
  EXPECT_TRUE(CheckSniffSubratingSent(0x0123));

  AdvanceTime(kCustomLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x0123));
}

TEST_F(SniffOffloadManagerTest, RecoverDuplicateConnectionFails) {
  // First simulate an active connection
  EXPECT_EQ(Simulate(ConnectionComplete(0x0123)), kPassthroughResume);

  SniffSnapshot snapshot;
  SniffConnectionSnapshot conn1;
  conn1.connection_handle = 0x0123;
  snapshot.connections.push_back(conn1);

  // Recovering snapshot with an existing handle returns AlreadyExists
  EXPECT_EQ(sniff_offload_manager().RecoverFromSnapshot(snapshot),
            Status::AlreadyExists());
}

TEST_F(SniffOffloadManagerTest, RecoverDuplicateConnectionInSnapshotFails) {
  SniffSnapshot snapshot;
  SniffConnectionSnapshot conn1;
  conn1.connection_handle = 0x0123;
  SniffConnectionSnapshot conn2;
  conn2.connection_handle = 0x0123;
  snapshot.connections.push_back(conn1);
  snapshot.connections.push_back(conn2);

  // Recovering snapshot containing duplicate handles returns AlreadyExists and
  // resets state
  EXPECT_EQ(sniff_offload_manager().RecoverFromSnapshot(snapshot),
            Status::AlreadyExists());

  // Verify rollback left manager reset and ready for new connections
  EXPECT_EQ(Simulate(ConnectionComplete(0x0123)), kPassthroughResume);
}

TEST_F(SniffOffloadManagerTest, RecoverStateExhaustedAllocatorFails) {
  SniffSnapshot snapshot;
  SniffConnectionSnapshot conn1;
  conn1.connection_handle = 0x0123;
  snapshot.connections.push_back(conn1);

  WithTestAllocator([](auto& allocator) { allocator.Exhaust(); });

  // Recovering snapshot when allocator is exhausted returns ResourceExhausted
  EXPECT_EQ(sniff_offload_manager().RecoverFromSnapshot(snapshot),
            Status::ResourceExhausted());
}

TEST_F(SniffOffloadManagerTest,
       InitiateHardwareResynchronizationSendsExitSniffMode) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;
  snapshot.subrating_max_latency = 0x0010;
  snapshot.subrating_min_remote_timeout = 0x0020;
  snapshot.subrating_min_local_timeout = 0x0030;

  SniffConnectionSnapshot conn1;
  conn1.connection_handle = 0x0123;
  conn1.max_interval = 0x0040;
  conn1.min_interval = 0x0020;
  conn1.attempt = 0x0004;
  conn1.timeout = 0x0008;

  SniffConnectionSnapshot conn2;
  conn2.connection_handle = 0x0456;
  conn2.max_interval = 0x0040;
  conn2.min_interval = 0x0020;
  conn2.attempt = 0x0004;
  conn2.timeout = 0x0008;

  snapshot.connections.push_back(conn1);
  snapshot.connections.push_back(conn2);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));

  EXPECT_TRUE(packets_to_controller().empty());

  sniff_offload_manager().InitiateHardwareResynchronization();

  // Should have sent ExitSniffMode commands for both connections with matching
  // handles
  EXPECT_TRUE(CheckSniffExitSent(0x0123));
  EXPECT_TRUE(CheckSniffExitSent(0x0456));
  EXPECT_TRUE(packets_to_controller().empty());
}

TEST_F(SniffOffloadManagerTest,
       InitiateHardwareResynchronizationNoConnectionsDoesNothing) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;
  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));

  EXPECT_TRUE(packets_to_controller().empty());
  sniff_offload_manager().InitiateHardwareResynchronization();
  EXPECT_TRUE(packets_to_controller().empty());
}

TEST_F(SniffOffloadManagerTest,
       InitiateHardwareResynchronizationHandlesBufferAllocationFailure) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;

  SniffConnectionSnapshot conn;
  conn.connection_handle = 0x0123;
  conn.max_interval = 0x0040;
  conn.min_interval = 0x0020;
  conn.attempt = 0x0004;
  conn.timeout = 0x0008;
  snapshot.connections.push_back(conn);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));

  WithTestAllocator([](auto& allocator) { allocator.Exhaust(); });

  sniff_offload_manager().InitiateHardwareResynchronization();

  EXPECT_EQ(
      PopLastError(),
      Error({ErrorReason::kCannotAllocateBuffer, ConnectionHandle{0x0123}}));
  EXPECT_TRUE(packets_to_controller().empty());
}

TEST_F(SniffOffloadManagerTest,
       RecoveredConnectionTransitionsToSniffOnInactivity) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;
  snapshot.subrating_max_latency = 0x0010;
  snapshot.subrating_min_remote_timeout = 0x0005;
  snapshot.subrating_min_local_timeout = 0x0005;

  SniffConnectionSnapshot conn;
  conn.connection_handle = 0x0123;
  conn.max_interval = 0x0040;
  conn.min_interval = 0x0020;
  conn.attempt = 0x0004;
  conn.timeout = 0x0008;
  conn.link_inactivity_timeout = 0x0064;
  conn.subrating_max_latency = 0x0004;
  conn.subrating_min_remote_timeout = 0x0002;
  conn.subrating_min_local_timeout = 0x0003;
  conn.allow_exit_sniff_on_rx = true;
  conn.allow_exit_sniff_on_tx = true;
  snapshot.connections.push_back(conn);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));

  sniff_offload_manager().InitiateHardwareResynchronization();
  EXPECT_TRUE(CheckSniffExitSent(0x0123));

  EXPECT_EQ(
      Simulate(ModeChangeEvent(0x0123, emboss::AclConnectionMode::ACTIVE)),
      kPassthroughResume);

  AdvanceTime(std::chrono::milliseconds(0x0064) + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x0123));
  EXPECT_TRUE(packets_to_controller().empty());
}

TEST_F(SniffOffloadManagerTest, RecoveredConnectionEnforcesAclExitRules) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;
  snapshot.subrating_max_latency = 0x0010;
  snapshot.subrating_min_remote_timeout = 0x0005;
  snapshot.subrating_min_local_timeout = 0x0005;

  SniffConnectionSnapshot conn;
  conn.connection_handle = 0x0123;
  conn.max_interval = 0x0040;
  conn.min_interval = 0x0020;
  conn.attempt = 0x0004;
  conn.timeout = 0x0008;
  conn.link_inactivity_timeout = 0x0064;
  conn.allow_exit_sniff_on_rx = false;
  conn.allow_exit_sniff_on_tx = true;
  snapshot.connections.push_back(conn);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));

  sniff_offload_manager().InitiateHardwareResynchronization();
  EXPECT_TRUE(CheckSniffExitSent(0x0123));

  EXPECT_EQ(Simulate(ModeChangeEvent(0x0123, emboss::AclConnectionMode::SNIFF)),
            kPassthroughResume);

  // RX traffic should NOT trigger exit sniff because allow_exit_sniff_on_rx is
  // false
  SimulateAclActivity(0x0123, SniffOffloadManager::Direction::kRx);
  EXPECT_FALSE(CheckSniffExitSent(0x0123));

  // TX traffic SHOULD trigger exit sniff because allow_exit_sniff_on_tx is true
  SimulateAclActivity(0x0123, SniffOffloadManager::Direction::kTx);
  EXPECT_TRUE(CheckSniffExitSent(0x0123));
}

TEST_F(SniffOffloadManagerTest, RecoverConnectionWithPendingParameters) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;

  SniffConnectionSnapshot conn;
  conn.connection_handle = 0x0123;
  snapshot.connections.push_back(conn);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));

  sniff_offload_manager().InitiateHardwareResynchronization();
  EXPECT_TRUE(CheckSniffExitSent(0x0123));

  EXPECT_EQ(
      Simulate(ModeChangeEvent(0x0123, emboss::AclConnectionMode::ACTIVE)),
      kPassthroughResume);

  AdvanceTime(kDefaultLinkInactivityTimeout * 2);
  EXPECT_TRUE(packets_to_controller().empty());

  EXPECT_EQ(Simulate(WriteSniffOffloadParameters(0x0123)), kInterceptResume);
  EXPECT_TRUE(CheckCommandCompleteEventSent(
      CommandOpcode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS,
      emboss::StatusCode::SUCCESS));
  EXPECT_TRUE(CheckSniffSubratingSent(0x0123));

  AdvanceTime(kDefaultLinkInactivityTimeout + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x0123));
  EXPECT_TRUE(packets_to_controller().empty());
}

TEST_F(SniffOffloadManagerTest, RecoverConnectionInPushActiveMode) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;
  snapshot.subrating_max_latency = 0x0010;
  snapshot.subrating_min_remote_timeout = 0x0005;
  snapshot.subrating_min_local_timeout = 0x0005;

  SniffConnectionSnapshot conn;
  conn.connection_handle = 0x0123;
  conn.max_interval = 0x0000;
  conn.min_interval = 0x0000;
  conn.link_inactivity_timeout = 0x0064;
  conn.subrating_max_latency = 0x0002;
  snapshot.connections.push_back(conn);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));

  sniff_offload_manager().InitiateHardwareResynchronization();
  EXPECT_TRUE(CheckSniffExitSent(0x0123));

  EXPECT_EQ(
      Simulate(ModeChangeEvent(0x0123, emboss::AclConnectionMode::ACTIVE)),
      kPassthroughResume);

  AdvanceTime(std::chrono::milliseconds(0x0064) * 2);
  EXPECT_TRUE(packets_to_controller().empty());
}

TEST_F(SniffOffloadManagerTest,
       ResynchronizationToleratesCommandDisallowedOnExitSniffMode) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;
  snapshot.subrating_max_latency = 0x0010;
  snapshot.subrating_min_remote_timeout = 0x0005;
  snapshot.subrating_min_local_timeout = 0x0005;

  SniffConnectionSnapshot conn;
  conn.connection_handle = 0x0123;
  conn.max_interval = 0x0040;
  conn.min_interval = 0x0020;
  conn.attempt = 0x0004;
  conn.timeout = 0x0008;
  conn.link_inactivity_timeout = 0x0064;
  snapshot.connections.push_back(conn);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));
  sniff_offload_manager().InitiateHardwareResynchronization();
  EXPECT_TRUE(CheckSniffExitSent(0x0123));

  // COMMAND_DISALLOWED during resynchronization phase should be tolerated as a
  // confirmation that the controller is already active.
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, ResynchronizationPhaseClearsOnModeChange) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;
  snapshot.subrating_max_latency = 0x0010;
  snapshot.subrating_min_remote_timeout = 0x0005;
  snapshot.subrating_min_local_timeout = 0x0005;

  SniffConnectionSnapshot conn;
  conn.connection_handle = 0x0123;
  conn.max_interval = 0x0040;
  conn.min_interval = 0x0020;
  conn.attempt = 0x0004;
  conn.timeout = 0x0008;
  conn.link_inactivity_timeout = 0x0064;
  snapshot.connections.push_back(conn);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));
  sniff_offload_manager().InitiateHardwareResynchronization();
  EXPECT_TRUE(CheckSniffExitSent(0x0123));

  // Confirm connection mode via ModeChangeEvent, transitioning connection to
  // steady state.
  EXPECT_EQ(
      Simulate(ModeChangeEvent(0x0123, emboss::AclConnectionMode::ACTIVE)),
      kPassthroughResume);

  // Subsequent COMMAND_DISALLOWED in steady state must be treated as a fatal
  // error.
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kCommandStatusFailed}));
}

TEST_F(SniffOffloadManagerTest, ResynchronizationPhaseClearsOnAclTraffic) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;
  snapshot.subrating_max_latency = 0x0010;
  snapshot.subrating_min_remote_timeout = 0x0005;
  snapshot.subrating_min_local_timeout = 0x0005;

  SniffConnectionSnapshot conn;
  conn.connection_handle = 0x0123;
  conn.max_interval = 0x0040;
  conn.min_interval = 0x0020;
  conn.attempt = 0x0004;
  conn.timeout = 0x0008;
  conn.link_inactivity_timeout = 0x0064;
  snapshot.connections.push_back(conn);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));
  sniff_offload_manager().InitiateHardwareResynchronization();
  EXPECT_TRUE(CheckSniffExitSent(0x0123));

  // ACL traffic on this link clears the resynchronization flag.
  SimulateAclActivity(0x0123, SniffOffloadManager::Direction::kRx);

  // Subsequent COMMAND_DISALLOWED in steady state must be treated as a fatal
  // error.
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kCommandStatusFailed}));
}

TEST_F(SniffOffloadManagerTest,
       ResynchronizationPhaseClearsOnInactivityTimeout) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;
  snapshot.subrating_max_latency = 0x0010;
  snapshot.subrating_min_remote_timeout = 0x0005;
  snapshot.subrating_min_local_timeout = 0x0005;

  SniffConnectionSnapshot conn;
  conn.connection_handle = 0x0123;
  conn.max_interval = 0x0040;
  conn.min_interval = 0x0020;
  conn.attempt = 0x0004;
  conn.timeout = 0x0008;
  conn.link_inactivity_timeout = 0x0064;
  snapshot.connections.push_back(conn);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));
  sniff_offload_manager().InitiateHardwareResynchronization();
  EXPECT_TRUE(CheckSniffExitSent(0x0123));

  // Inactivity timeout triggers SendEnterSniffMode and clears resync flag.
  AdvanceTime(std::chrono::milliseconds(0x0064) + kTick);
  EXPECT_TRUE(CheckSniffModeSent(0x0123));

  // Subsequent COMMAND_DISALLOWED is now rejected.
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  EXPECT_EQ(PopLastError(), Error({ErrorReason::kCommandStatusFailed}));
}

TEST_F(SniffOffloadManagerTest,
       PreCrashEventsDoNotExhaustResynchronizationTolerance) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;
  snapshot.subrating_max_latency = 0x0010;
  snapshot.subrating_min_remote_timeout = 0x0005;
  snapshot.subrating_min_local_timeout = 0x0005;

  SniffConnectionSnapshot conn1;
  conn1.connection_handle = 0x0123;
  conn1.max_interval = 0x0040;
  conn1.min_interval = 0x0020;
  conn1.attempt = 0x0004;
  conn1.timeout = 0x0008;
  conn1.link_inactivity_timeout = 0x0064;
  snapshot.connections.push_back(conn1);

  SniffConnectionSnapshot conn2;
  conn2.connection_handle = 0x0456;
  conn2.max_interval = 0x0040;
  conn2.min_interval = 0x0020;
  conn2.attempt = 0x0004;
  conn2.timeout = 0x0008;
  conn2.link_inactivity_timeout = 0x0064;
  snapshot.connections.push_back(conn2);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));
  sniff_offload_manager().InitiateHardwareResynchronization();
  EXPECT_TRUE(CheckSniffExitSent(0x0123));
  EXPECT_TRUE(CheckSniffExitSent(0x0456));

  // Pre-crash orphan command status packet arriving after reboot.
  EXPECT_EQ(SimulateCommandStatus(MakeCommandStatus(
                CommandOpcode::EXIT_SNIFF_MODE, emboss::StatusCode::SUCCESS)),
            OkStatus());

  // Resynchronization responses arriving for each connection with
  // COMMAND_DISALLOWED are both tolerated.
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());
  EXPECT_EQ(SimulateCommandStatus(
                MakeCommandStatus(CommandOpcode::EXIT_SNIFF_MODE,
                                  emboss::StatusCode::COMMAND_DISALLOWED)),
            OkStatus());

  EXPECT_TRUE(NoErrors());
}

TEST_F(SniffOffloadManagerTest, ModeChangeEventWithFailureStatusIsIgnored) {
  SniffSnapshot snapshot;
  snapshot.sniff_enabled = true;
  snapshot.subrating_max_latency = 0x0010;
  snapshot.subrating_min_remote_timeout = 0x0005;
  snapshot.subrating_min_local_timeout = 0x0005;

  SniffConnectionSnapshot conn;
  conn.connection_handle = 0x0123;
  conn.max_interval = 0x0040;
  conn.min_interval = 0x0020;
  conn.attempt = 0x0004;
  conn.timeout = 0x0008;
  conn.link_inactivity_timeout = 0x0064;
  snapshot.connections.push_back(conn);

  PW_TEST_EXPECT_OK(sniff_offload_manager().RecoverFromSnapshot(snapshot));
  sniff_offload_manager().InitiateHardwareResynchronization();
  EXPECT_TRUE(CheckSniffExitSent(0x0123));

  // Simulate ModeChangeEvent with a failure status.
  EXPECT_EQ(Simulate(ModeChangeEvent(0x0123,
                                     emboss::AclConnectionMode::SNIFF,
                                     emboss::StatusCode::COMMAND_DISALLOWED)),
            kPassthroughResume);

  // The failed event should be ignored and not disrupt error-free operation.
  EXPECT_TRUE(NoErrors());
}

#endif  // PW_BLUETOOTH_PROXY_CONFIG_ENABLE_RECOVERY

[[maybe_unused]] std::optional<SniffOffloadManager::CommandOpcode>
SniffOffloadManagerTest::SentCommand::opcode() {
  std::array<std::byte, emboss::CommandHeader::IntrinsicSizeInBytes()> scratch;
  auto span = buf->Get(scratch);
  emboss::CommandHeaderView view(span.data(), span.size());
  if (!view.Ok()) {
    return std::nullopt;
  }

  return CommandOpcode{cpp23::to_underlying(view.opcode().Read())};
}

bool SniffOffloadManagerTest::Error::operator==(const Error& other) const {
  return reason == other.reason && handle == other.handle;
}

SniffOffloadManagerTest::ControllerEvent
SniffOffloadManagerTest::ConnectionComplete(ConnectionHandle handle,
                                            emboss::StatusCode status,
                                            emboss::LinkType link_type) {
  auto alloc = internal_allocator().MakeUnique<std::byte[]>(
      emboss::ConnectionCompleteEvent::IntrinsicSizeInBytes());
  PW_CHECK(alloc != nullptr, "Test alloc failed");
  memset(alloc.get(), 0, alloc.size());

  MultiBuf::Instance buf{internal_allocator_};
  PW_CHECK(buf->TryReserveForPushBack());

  emboss::ConnectionCompleteEventWriter writer(alloc.get(), alloc.size());
  PW_CHECK(writer.IsComplete());
  writer.header().event_code().Write(emboss::EventCode::CONNECTION_COMPLETE);
  writer.header().parameter_total_size().Write(
      emboss::ConnectionCompleteEvent::IntrinsicSizeInBytes() -
      emboss::EventHeader::IntrinsicSizeInBytes());
  writer.link_type().Write(link_type);
  writer.connection_handle().Write(cpp23::to_underlying(handle));
  writer.status().Write(status);
  PW_CHECK(writer.Ok());

  buf->PushBack(std::move(alloc));
  EventCode event_code{
      cpp23::to_underlying(emboss::EventCode::CONNECTION_COMPLETE)};

  return {std::move(buf), event_code};
}

SniffOffloadManagerTest::ControllerEvent
SniffOffloadManagerTest::DisconnectionComplete(ConnectionHandle handle,
                                               emboss::StatusCode status,
                                               emboss::StatusCode reason) {
  auto alloc = internal_allocator().MakeUnique<std::byte[]>(
      emboss::DisconnectionCompleteEvent::IntrinsicSizeInBytes());
  PW_CHECK(alloc != nullptr, "Test alloc failed");
  memset(alloc.get(), 0, alloc.size());

  MultiBuf::Instance buf{internal_allocator_};
  PW_CHECK(buf->TryReserveForPushBack());

  emboss::DisconnectionCompleteEventWriter writer(alloc.get(), alloc.size());
  PW_CHECK(writer.IsComplete());
  writer.header().event_code().Write(emboss::EventCode::DISCONNECTION_COMPLETE);
  writer.header().parameter_total_size().Write(
      emboss::DisconnectionCompleteEvent::IntrinsicSizeInBytes() -
      emboss::EventHeader::IntrinsicSizeInBytes());
  writer.connection_handle().Write(cpp23::to_underlying(handle));
  writer.status().Write(status);
  writer.reason().Write(reason);
  PW_CHECK(writer.Ok());

  buf->PushBack(std::move(alloc));
  EventCode event_code{
      cpp23::to_underlying(emboss::EventCode::DISCONNECTION_COMPLETE)};

  return {std::move(buf), event_code};
}

SniffOffloadManagerTest::HostCommand
SniffOffloadManagerTest::WriteSniffOffloadEnable(
    bool enable,
    bool suppress_mode_change_event,
    bool suppress_sniff_subrating) {
  auto alloc = internal_allocator().MakeUnique<std::byte[]>(
      vendor::android_hci::WriteSniffOffloadEnableCommand::
          IntrinsicSizeInBytes());
  PW_CHECK(alloc != nullptr, "Test alloc failed");
  memset(alloc.get(), 0, alloc.size());

  MultiBuf::Instance buf{internal_allocator_};
  PW_CHECK(buf->TryReserveForPushBack());

  vendor::android_hci::WriteSniffOffloadEnableCommandWriter writer(
      alloc.get(), alloc.size());
  PW_CHECK(writer.IsComplete());
  writer.header().opcode().Write(
      emboss::OpCode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE);
  writer.header().parameter_total_size().Write(
      vendor::android_hci::WriteSniffOffloadEnableCommand::
          IntrinsicSizeInBytes() -
      emboss::CommandHeader::IntrinsicSizeInBytes());
  writer.enable().Write(emboss::GenericEnableParam{enable});
  writer.suppress_mode_change_event().Write(
      vendor::android_hci::SniffOffloadEventSuppression{
          suppress_mode_change_event});
  writer.suppress_sniff_subrating_event().Write(
      vendor::android_hci::SniffOffloadEventSuppression{
          suppress_sniff_subrating});
  writer.max_latency().Write(0x0002);
  writer.min_remote_timeout().Write(0);
  writer.min_local_timeout().Write(0);
  PW_CHECK(writer.Ok());

  buf->PushBack(std::move(alloc));
  SniffOffloadManager::CommandOpcode opcode{
      cpp23::to_underlying(emboss::OpCode::ANDROID_WRITE_SNIFF_OFFLOAD_ENABLE)};

  return {std::move(buf), opcode};
}

SniffOffloadManagerTest::HostCommand
SniffOffloadManagerTest::WriteSniffOffloadParameters(
    ConnectionHandle handle, SniffOffloadParameters&& parameters) {
  auto alloc = internal_allocator().MakeUnique<std::byte[]>(
      vendor::android_hci::WriteSniffOffloadParametersCommand::
          IntrinsicSizeInBytes());
  PW_CHECK(alloc != nullptr, "Test alloc failed");
  memset(alloc.get(), 0, alloc.size());

  MultiBuf::Instance buf{internal_allocator_};
  PW_CHECK(buf->TryReserveForPushBack());

  vendor::android_hci::WriteSniffOffloadParametersCommandWriter writer(
      alloc.get(), alloc.size());
  PW_CHECK(writer.IsComplete());
  writer.header().opcode().Write(
      emboss::OpCode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS);
  writer.header().parameter_total_size().Write(
      vendor::android_hci::WriteSniffOffloadParametersCommand::
          IntrinsicSizeInBytes() -
      emboss::CommandHeader::IntrinsicSizeInBytes());
  writer.connection_handle().Write(cpp23::to_underlying(handle));
  writer.max_interval().Write(parameters.sniff_max_interval);
  writer.min_interval().Write(parameters.sniff_min_interval);
  writer.attempts().Write(parameters.sniff_attempts);
  writer.sniff_timeout().Write(parameters.sniff_timeout);
  writer.link_inactivity_timeout().Write(parameters.link_inactivity_timeout);
  writer.max_latency().Write(parameters.subrating_max_latency);
  writer.min_remote_timeout().Write(parameters.subrating_min_remote_timeout);
  writer.min_local_timeout().Write(parameters.subrating_min_local_timeout);
  writer.allow_exit_sniff_on_rx().Write(
      vendor::android_hci::SniffOffloadAllowExit{
          parameters.allow_exit_sniff_on_rx});
  writer.allow_exit_sniff_on_tx().Write(
      vendor::android_hci::SniffOffloadAllowExit{
          parameters.allow_exit_sniff_on_tx});
  PW_CHECK(writer.Ok());

  buf->PushBack(std::move(alloc));
  SniffOffloadManager::CommandOpcode opcode{cpp23::to_underlying(
      emboss::OpCode::ANDROID_WRITE_SNIFF_OFFLOAD_PARAMETERS)};

  return {std::move(buf), opcode};
}

SniffOffloadManagerTest::ControllerEvent
SniffOffloadManagerTest::ModeChangeEvent(uint16_t connection_handle,
                                         emboss::AclConnectionMode mode,
                                         emboss::StatusCode status) {
  auto alloc = internal_allocator().MakeUnique<std::byte[]>(
      emboss::ModeChangeEvent::IntrinsicSizeInBytes());
  PW_CHECK(alloc != nullptr, "Test alloc failed");
  memset(alloc.get(), 0, alloc.size());

  MultiBuf::Instance buf{internal_allocator_};
  PW_CHECK(buf->TryReserveForPushBack());

  emboss::ModeChangeEventWriter writer(alloc.get(), alloc.size());
  PW_CHECK(writer.IsComplete());
  writer.header().event_code().Write(emboss::EventCode::MODE_CHANGE);
  writer.header().parameter_total_size().Write(
      emboss::ModeChangeEvent::IntrinsicSizeInBytes() -
      emboss::EventHeader::IntrinsicSizeInBytes());
  writer.status().Write(status);
  writer.connection_handle().Write(connection_handle);
  writer.current_mode().Write(mode);
  PW_CHECK(writer.Ok());

  buf->PushBack(std::move(alloc));
  EventCode event_code{cpp23::to_underlying(emboss::EventCode::MODE_CHANGE)};

  return {std::move(buf), event_code};
}

SniffOffloadManagerTest::ControllerEvent
SniffOffloadManagerTest::SniffSubratingEvent(
    [[maybe_unused]] uint16_t connection_handle) {
  // TODO: pwbug.dev/482481726 - Need emboss definition for this.
  auto alloc = internal_allocator().MakeUnique<std::byte[]>(
      emboss::EventHeader::IntrinsicSizeInBytes());
  PW_CHECK(alloc != nullptr, "Test alloc failed");
  memset(alloc.get(), 0, alloc.size());

  MultiBuf::Instance buf{internal_allocator_};
  PW_CHECK(buf->TryReserveForPushBack());

  emboss::EventHeaderWriter writer(alloc.get(), alloc.size());
  PW_CHECK(writer.IsComplete());
  writer.event_code().Write(emboss::EventCode::SNIFF_SUBRATING);
  writer.parameter_total_size().Write(0);
  PW_CHECK(writer.Ok());

  buf->PushBack(std::move(alloc));
  EventCode event_code{
      cpp23::to_underlying(emboss::EventCode::SNIFF_SUBRATING)};

  return {std::move(buf), event_code};
}

MultiBuf::Instance SniffOffloadManagerTest::MakeCommandStatus(
    SniffOffloadManager::CommandOpcode opcode, emboss::StatusCode status) {
  auto alloc = internal_allocator().MakeUnique<std::byte[]>(
      emboss::CommandStatusEvent::IntrinsicSizeInBytes());
  PW_CHECK(alloc != nullptr, "Test alloc failed");
  memset(alloc.get(), 0, alloc.size());

  MultiBuf::Instance buf{internal_allocator_};
  PW_CHECK(buf->TryReserveForPushBack());

  emboss::CommandStatusEventWriter writer(alloc.get(), alloc.size());
  PW_CHECK(writer.IsComplete());
  writer.header().event_code().Write(emboss::EventCode::COMMAND_STATUS);
  writer.header().parameter_total_size().Write(
      emboss::CommandStatusEvent::IntrinsicSizeInBytes() -
      emboss::EventHeader::IntrinsicSizeInBytes());
  writer.status().Write(status);
  writer.command_opcode_enum().Write(opcode);
  PW_CHECK(writer.Ok());

  buf->PushBack(std::move(alloc));
  return buf;
}

void SniffOffloadManagerTest::SimulateAclActivity(
    uint16_t handle, SniffOffloadManager::Direction direction, bool valid) {
  if (!valid) {
    sniff_offload_manager().ProcessAclPacket(MakeZeroBuffer(), direction);
    SyncWithDispatcher();
    return;
  }

  auto alloc = internal_allocator().MakeUnique<std::byte[]>(
      emboss::AclDataFrameHeader::IntrinsicSizeInBytes());
  PW_CHECK(alloc != nullptr, "Test alloc failed");
  memset(alloc.get(), 0, alloc.size());

  MultiBuf::Instance buf{internal_allocator_};
  PW_CHECK(buf->TryReserveForPushBack());

  emboss::AclDataFrameHeaderWriter writer(alloc.get(), alloc.size());
  PW_CHECK(writer.IsComplete());
  writer.handle().Write(handle);
  writer.packet_boundary_flag().Write(
      emboss::AclDataPacketBoundaryFlag::FIRST_NON_FLUSHABLE);
  writer.broadcast_flag().Write(
      emboss::AclDataPacketBroadcastFlag::POINT_TO_POINT);
  writer.data_total_length().Write(0);
  PW_CHECK(writer.Ok());

  buf->PushBack(std::move(alloc));
  sniff_offload_manager().ProcessAclPacket(std::move(buf), direction);
  SyncWithDispatcher();
}

SniffOffloadManagerTest::ControllerEvent
SniffOffloadManagerTest::MakeLeGetVendorCapabilitiesCommandCompleteEvent(
    size_t size,
    emboss::StatusCode status,
    uint8_t version_major,
    uint8_t version_minor) {
  auto alloc = internal_allocator().MakeUnique<std::byte[]>(size);
  PW_CHECK(alloc != nullptr, "Test alloc failed");
  memset(alloc.get(), 0, alloc.size());

  MultiBuf::Instance buf{internal_allocator()};
  PW_CHECK(buf->TryReserveForPushBack());

  vendor::android_hci::LEGetVendorCapabilitiesCommandCompleteEventWriter writer(
      alloc.get(), size);

  // We do not check IsComplete() for the entire writer because the buffer is
  // artificially small. Instead check IsComplete() per-field before writing.
  if (writer.command_complete().header().event_code().IsComplete()) {
    writer.command_complete().header().event_code().Write(
        emboss::EventCode::COMMAND_COMPLETE);
  }
  if (writer.command_complete().header().parameter_total_size().IsComplete()) {
    writer.command_complete().header().parameter_total_size().Write(size - 2);
  }
  if (writer.command_complete().num_hci_command_packets().IsComplete()) {
    writer.command_complete().num_hci_command_packets().Write(1);
  }
  if (writer.command_complete().command_opcode().IsComplete()) {
    writer.command_complete().command_opcode().Write(
        emboss::OpCode::ANDROID_LE_GET_VENDOR_CAPABILITIES);
  }
  if (writer.status().IsComplete()) {
    writer.status().Write(status);
  }
  if (writer.sniff_offload_support().IsComplete()) {
    writer.sniff_offload_support().Write(
        vendor::android_hci::Capability::NOT_CAPABLE);
  }
  if (writer.version_supported().IsComplete()) {
    writer.version_supported().major_number().Write(version_major);
    writer.version_supported().minor_number().Write(version_minor);
  }

  buf->PushBack(std::move(alloc));
  return ControllerEvent{
      std::move(buf),
      EventCode{cpp23::to_underlying(emboss::EventCode::COMMAND_COMPLETE)}};
}

MultiBuf::Instance SniffOffloadManagerTest::MakeZeroBuffer(size_t size) {
  MultiBuf::Instance buf{internal_allocator()};
  PW_CHECK(buf->TryReserveForPushBack());

  if (size > 0) {
    auto alloc = internal_allocator().MakeUnique<std::byte[]>(size);
    PW_CHECK(alloc != nullptr, "Test alloc failed");
    memset(alloc.get(), 0, alloc.size());
    buf->PushBack(std::move(alloc));
  }

  return buf;
}

#define VERIFY_OR_RETURN(pred)                                            \
  do {                                                                    \
    if (!(pred)) {                                                        \
      PW_LOG_INFO("%s:%d: `" #pred "` unsatisfied.", __FILE__, __LINE__); \
      return false;                                                       \
    }                                                                     \
  } while (0)

bool SniffOffloadManagerTest::CheckSniffSubratingSent(
    std::optional<uint16_t> connection_handle) {
  VERIFY_OR_RETURN(!packets_to_controller().empty());

  VERIFY_OR_RETURN(packets_to_controller().front().completion ==
                   SniffOffloadManager::CompletionEvent::kCommandComplete);

  std::array<std::byte, emboss::SniffSubratingCommand::IntrinsicSizeInBytes()>
      scratch;
  auto span = packets_to_controller().front().buf->Get(scratch);
  emboss::SniffSubratingCommandView view(span.data(), span.size());

  VERIFY_OR_RETURN(view.Ok());
  VERIFY_OR_RETURN(view.header().opcode().Read() ==
                   emboss::OpCode::SNIFF_SUBRATING);

  if (connection_handle.has_value()) {
    VERIFY_OR_RETURN(view.connection_handle().Read() == *connection_handle);
  }

  packets_to_controller().pop_front();
  return true;
}

bool SniffOffloadManagerTest::CheckSniffModeSent(
    std::optional<uint16_t> connection_handle) {
  VERIFY_OR_RETURN(!packets_to_controller().empty());

  std::array<std::byte, emboss::SniffModeCommand::IntrinsicSizeInBytes()>
      scratch;
  auto span = packets_to_controller_.front().buf->Get(scratch);
  emboss::SniffModeCommandView view(span.data(), span.size());

  VERIFY_OR_RETURN(view.Ok());
  VERIFY_OR_RETURN(view.header().opcode().Read() == emboss::OpCode::SNIFF_MODE);

  if (connection_handle.has_value()) {
    VERIFY_OR_RETURN(view.connection_handle().Read() == *connection_handle);
  }

  packets_to_controller_.pop_front();
  return true;
}

bool SniffOffloadManagerTest::CheckSniffExitSent(
    std::optional<uint16_t> connection_handle) {
  VERIFY_OR_RETURN(!packets_to_controller().empty());

  std::array<std::byte, emboss::ExitSniffModeCommand::IntrinsicSizeInBytes()>
      scratch;
  auto span = packets_to_controller().front().buf->Get(scratch);
  emboss::ExitSniffModeCommandView view(span.data(), span.size());

  VERIFY_OR_RETURN(view.Ok());
  VERIFY_OR_RETURN(view.header().opcode().Read() ==
                   emboss::OpCode::EXIT_SNIFF_MODE);

  if (connection_handle.has_value()) {
    VERIFY_OR_RETURN(view.connection_handle().Read() == *connection_handle);
  }

  packets_to_controller_.pop_front();
  return true;
}

bool SniffOffloadManagerTest::CheckCommandCompleteEventSent(
    std::optional<CommandOpcode> opcode,
    std::optional<emboss::StatusCode> status) {
  VERIFY_OR_RETURN(!packets_to_host().empty());

  std::array<std::byte,
             emboss::SimpleCommandCompleteEvent::IntrinsicSizeInBytes()>
      scratch;
  auto span = packets_to_host().front()->Get(scratch);
  emboss::SimpleCommandCompleteEventView view(span.data(), span.size());

  VERIFY_OR_RETURN(view.command_complete().Ok());
  VERIFY_OR_RETURN(view.command_complete().header().event_code().Read() ==
                   emboss::EventCode::COMMAND_COMPLETE);
  VERIFY_OR_RETURN(
      view.command_complete().header().parameter_total_size().Read() ==
      emboss::SimpleCommandCompleteEvent::IntrinsicSizeInBytes() -
          emboss::EventHeader::IntrinsicSizeInBytes());

  if (opcode.has_value()) {
    VERIFY_OR_RETURN(view.command_complete().command_opcode().Read() ==
                     *opcode);
  }

  if (status.has_value()) {
    VERIFY_OR_RETURN(view.status().Ok());
    VERIFY_OR_RETURN(view.status().Read() == *status);
  }

  packets_to_host().pop_front();
  return true;
}

[[maybe_unused]] bool SniffOffloadManagerTest::CheckCommandStatusEventSent(
    std::optional<CommandOpcode> opcode,
    std::optional<emboss::StatusCode> status) {
  VERIFY_OR_RETURN(!packets_to_host().empty());

  std::array<std::byte, emboss::CommandStatusEvent::IntrinsicSizeInBytes()>
      scratch;
  auto span = packets_to_host().front()->Get(scratch);
  emboss::CommandStatusEventView view(span.data(), span.size());

  VERIFY_OR_RETURN(view.Ok());
  VERIFY_OR_RETURN(view.header().event_code().Read() ==
                   emboss::EventCode::COMMAND_STATUS);

  if (opcode.has_value()) {
    VERIFY_OR_RETURN(view.command_opcode_enum().Read() == *opcode);
  }
  if (status.has_value()) {
    VERIFY_OR_RETURN(view.status().Read() == *status);
  }

  packets_to_host().pop_front();
  return true;
}

bool SniffOffloadManagerTest::CheckLeGetVendorCapabilitiesCommandCompleteEvent(
    const MultiBuf& event,
    std::optional<emboss::StatusCode> expected_status,
    std::optional<vendor::android_hci::Capability>
        expected_sniff_offload_support,
    std::optional<uint8_t> expected_version_major,
    std::optional<uint8_t> expected_version_minor) {
  std::array<std::byte,
             vendor::android_hci::LEGetVendorCapabilitiesCommandCompleteEvent::
                 IntrinsicSizeInBytes()>
      scratch;
  auto span = event.Get(scratch);
  vendor::android_hci::LEGetVendorCapabilitiesCommandCompleteEventView view(
      span.data(), span.size());

  VERIFY_OR_RETURN(view.Ok());
  VERIFY_OR_RETURN(view.command_complete().header().event_code().Read() ==
                   emboss::EventCode::COMMAND_COMPLETE);
  VERIFY_OR_RETURN(view.command_complete().command_opcode().Read() ==
                   emboss::OpCode::ANDROID_LE_GET_VENDOR_CAPABILITIES);
  VERIFY_OR_RETURN(
      view.command_complete().header().parameter_total_size().Read() ==
      event.size() - emboss::EventHeader::IntrinsicSizeInBytes());

  if (expected_status.has_value()) {
    VERIFY_OR_RETURN(view.status().Read() == *expected_status);
  }

  if (expected_sniff_offload_support.has_value()) {
    VERIFY_OR_RETURN(view.sniff_offload_support().Read() ==
                     *expected_sniff_offload_support);
  }

  if (expected_version_major.has_value()) {
    VERIFY_OR_RETURN(view.version_supported().major_number().Read() ==
                     *expected_version_major);
  }

  if (expected_version_minor.has_value()) {
    VERIFY_OR_RETURN(view.version_supported().minor_number().Read() ==
                     *expected_version_minor);
  }

  return true;
}

#undef VERIFY_OR_RETURN

}  // namespace
}  // namespace pw::bluetooth::proxy::hci
