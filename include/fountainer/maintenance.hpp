// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Wartung und Diagnose (Konzept §15.2/§17). Gefaehrliche Operationen stehen
// bewusst NICHT neben der normalen Pumpensteuerung und tragen deutliche
// Namen. Diagnosekommandos (wd_fault, link_fault) muessen ueber
// ClientOptions::enable_test_commands freigeschaltet werden.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>

#include <fountainer/commands.hpp>
#include <fountainer/datapoints/manager.hpp>
#include <fountainer/result.hpp>

namespace fountainer {

// Network_Save-Werte (Kommando-Datenpunkt, task_com.c):
//   1 = persistieren, 2 = reboot, 3 = restore backup, 4 = trial reboot.
enum class NetworkSaveAction : std::uint8_t {
    Persist = 1,
    Reboot = 2,
    RestoreBackup = 3,
    TrialReboot = 4,
};

class DiagnosticsService {
public:
    using EnabledFn = std::function<bool()>;

    void bind(CommandService& commands, EnabledFn enabled);

    // Injiziert einen Watchdog-Fault (blockiert den Messzyklus fuer die
    // angegebene Dauer). NUR fuer Geraetetests.
    Result<CommandResult> inject_watchdog_fault(std::chrono::seconds duration);

    // Erzwingt POOR-Link fuer die angegebene Dauer. NUR fuer Geraetetests.
    Result<CommandResult> force_poor_link(std::chrono::seconds duration);

private:
    Result<CommandResult> guarded(const char* command,
                                  std::chrono::seconds duration);

    CommandService* commands_ = nullptr;
    EnabledFn enabled_;
};

class MaintenanceService {
public:
    void bind(DatapointManager& manager, CommandService& commands,
              DiagnosticsService::EnabledFn test_commands_enabled);

    DiagnosticsService& diagnostics() noexcept { return diagnostics_; }

    // Netzwerkkonfiguration persistieren (Network_Save = 1). Die
    // destruktiven Varianten (2/3/4) sind absichtlich einzeln benannt.
    Result<WriteResult> persist_network_config();

    // DESTRUKTIV: Geraet boott neu bzw. faehrt den Trial-/Restore-Pfad.
    Result<WriteResult> network_save_dangerous(NetworkSaveAction action);

private:
    DatapointManager* manager_ = nullptr;
    DiagnosticsService diagnostics_;
};

}  // namespace fountainer
