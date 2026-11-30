// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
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

// Diagnosekommandos fuer Geraetetests (wd_fault, link_fault). Synchron:
// nicht vom IO-Thread rufen. Die Dauer geht in Sekunden als duration_steps
// an das Geraet.
class DiagnosticsService {
public:
    // Liefert, ob Testkommandos aktuell freigeschaltet sind.
    using EnabledFn = std::function<bool()>;

    // enabled wird bei jedem Aufruf abgefragt (ClientOptions::enable_test_commands).
    void bind(CommandService& commands, EnabledFn enabled);

    // Beide: gesperrt -> InvalidState, Dauer <= 0 -> OutOfRange, ungebunden ->
    // Internal (jeweils ohne Netzwerkzugriff).

    // Injiziert einen Watchdog-Fault (blockiert den Messzyklus fuer die
    // angegebene Dauer). NUR fuer Geraetetests.
    Result<CommandResult> inject_watchdog_fault(std::chrono::seconds duration);

    // Erzwingt POOR-Link fuer die angegebene Dauer. NUR fuer Geraetetests.
    Result<CommandResult> force_poor_link(std::chrono::seconds duration);

private:
    // Gemeinsame Pruefungen (gebunden, freigeschaltet, Dauer > 0), dann
    // CommandService::raw().
    Result<CommandResult> guarded(const char* command,
                                  std::chrono::seconds duration);

    CommandService* commands_ = nullptr;
    EnabledFn enabled_;
};

// Wartungsoperationen ueber den Kommando-Datenpunkt Network_Save plus
// Zugang zu den Diagnosekommandos. Synchron (nicht vom IO-Thread);
// ungebunden liefern die Methoden Internal.
class MaintenanceService {
public:
    // Verdrahtung durch den Client; reicht die Freigabe an diagnostics() weiter.
    void bind(DatapointManager& manager, CommandService& commands,
              DiagnosticsService::EnabledFn test_commands_enabled);

    // Diagnosekommandos; nutzbar nur mit enable_test_commands.
    DiagnosticsService& diagnostics() noexcept { return diagnostics_; }

    // Netzwerkkonfiguration persistieren (Network_Save = 1). Die
    // destruktiven Varianten (2/3/4) sind absichtlich einzeln benannt.
    Result<WriteResult> persist_network_config();

    // DESTRUKTIV: Geraet boott neu bzw. faehrt den Trial-/Restore-Pfad.
    // Schreibt den Wert von action ungefiltert auf Network_Save (auch
    // Persist); eine Ablehnung zeigt WriteResult::applied() == false.
    Result<WriteResult> network_save_dangerous(NetworkSaveAction action);

private:
    DatapointManager* manager_ = nullptr;
    DiagnosticsService diagnostics_;
};

}  // namespace fountainer
