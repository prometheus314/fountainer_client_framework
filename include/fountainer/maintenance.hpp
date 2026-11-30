// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Maintenance and diagnostics (concept §15.2/§17), deliberately separate from
// normal pump control. Diagnostic commands (wd_fault, link_fault) require
// ClientOptions::enable_test_commands.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>

#include <fountainer/commands.hpp>
#include <fountainer/datapoints/manager.hpp>
#include <fountainer/result.hpp>

namespace fountainer {

// Values of the command datapoint Network_Save (task_com.c).
enum class NetworkSaveAction : std::uint8_t {
    Persist = 1,
    Reboot = 2,
    RestoreBackup = 3,
    TrialReboot = 4,
};

// Synchronous: do not call from the IO thread. The duration is sent to the
// device in seconds as duration_steps.
class DiagnosticsService {
public:
    using EnabledFn = std::function<bool()>;

    // enabled is queried on every call.
    void bind(CommandService& commands, EnabledFn enabled);

    // Both: disabled -> InvalidState, duration <= 0 -> OutOfRange, unbound ->
    // Internal (each without network access).

    // Blocks the measurement cycle for the duration. ONLY for device tests.
    Result<CommandResult> inject_watchdog_fault(std::chrono::seconds duration);

    // Forces POOR link. ONLY for device tests.
    Result<CommandResult> force_poor_link(std::chrono::seconds duration);

private:
    Result<CommandResult> guarded(const char* command,
                                  std::chrono::seconds duration);

    CommandService* commands_ = nullptr;
    EnabledFn enabled_;
};

// Synchronous (not from the IO thread); unbound, the methods return Internal.
class MaintenanceService {
public:
    void bind(DatapointManager& manager, CommandService& commands,
              DiagnosticsService::EnabledFn test_commands_enabled);

    DiagnosticsService& diagnostics() noexcept { return diagnostics_; }

    // Network_Save = 1; the destructive variants are intentionally separate.
    Result<WriteResult> persist_network_config();

    // DESTRUCTIVE: the device reboots or runs the trial/restore path. action
    // goes to Network_Save unfiltered; a rejection shows applied() == false.
    Result<WriteResult> network_save_dangerous(NetworkSaveAction action);

private:
    DatapointManager* manager_ = nullptr;
    DiagnosticsService diagnostics_;
};

}  // namespace fountainer
