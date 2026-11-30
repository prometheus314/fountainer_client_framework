// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementierung von MaintenanceService und DiagnosticsService.
#include "fountainer/maintenance.hpp"

#include <fountainer/datapoints/generated.hpp>

namespace fountainer {

// Merkt sich den CommandService als Zeiger (muss den Service ueberleben)
// und die Freigabefunktion. Ohne Sperre — einmalig vor der Nutzung.
void DiagnosticsService::bind(CommandService& commands, EnabledFn enabled)
{
    commands_ = &commands;
    enabled_ = std::move(enabled);
}

// Gemeinsamer Rumpf der Testkommandos. Reihenfolge der Pruefungen:
// gebunden? -> freigeschaltet (bei jedem Aufruf neu gefragt; fehlende
// Freigabefunktion zaehlt als gesperrt)? -> Dauer positiv? Erst dann geht
// das Kommando blockierend ueber CommandService::raw() hinaus, also nicht
// vom IO-Thread rufen.
Result<CommandResult> DiagnosticsService::guarded(const char* command,
                                                  std::chrono::seconds duration)
{
    if (commands_ == nullptr) {
        return fail(internal_error("DiagnosticsService is not bound to a client"));
    }
    if (!enabled_ || !enabled_()) {
        return fail(make_error(
            ErrorDomain::Configuration, ErrorCode::InvalidState,
            std::string(command) +
                " is a device test command — enable it explicitly via "
                "ClientOptions::enable_test_commands"));
    }
    if (duration <= std::chrono::seconds::zero()) {
        return fail(validation_error(ErrorCode::OutOfRange,
                                     "duration must be positive"));
    }

    // Diagnosekommandos transportieren die Dauer direkt in Sekunden ueber
    // duration_steps (task_com_apply_command/link_fault, command.c/wd_fault).
    return commands_->raw(command, std::nullopt,
                          static_cast<std::uint32_t>(duration.count()),
                          protocol::OperationPriority::InteractiveControl);
}

// Testkommando "wd_fault" mit der Dauer in Sekunden.
Result<CommandResult> DiagnosticsService::inject_watchdog_fault(
    std::chrono::seconds duration)
{
    return guarded("wd_fault", duration);
}

// Testkommando "link_fault" mit der Dauer in Sekunden.
Result<CommandResult> DiagnosticsService::force_poor_link(std::chrono::seconds duration)
{
    return guarded("link_fault", duration);
}

// Merkt sich den Manager als Zeiger und verdrahtet den eingebetteten
// DiagnosticsService mit CommandService und Freigabefunktion.
void MaintenanceService::bind(DatapointManager& manager, CommandService& commands,
                              DiagnosticsService::EnabledFn test_commands_enabled)
{
    manager_ = &manager;
    diagnostics_.bind(commands, std::move(test_commands_enabled));
}

// Schreibt Network_Save = Persist; die harmlose, eigens benannte Variante
// von network_save_dangerous() mit denselben Fehlerfaellen.
Result<WriteResult> MaintenanceService::persist_network_config()
{
    return network_save_dangerous(NetworkSaveAction::Persist);
}

// Schreibt den uebergebenen Aktionswert unveraendert auf Network_Save
// (blockierender, typisierter dp_write). Es gibt keine Rueckfrage und keine
// Freischaltung — der Schutz ist allein der Methodenname. Ungebunden ->
// Internal. Eine Ablehnung des Geraets steht im WriteResult
// (applied() == false), sie ist hier kein Error.
Result<WriteResult> MaintenanceService::network_save_dangerous(NetworkSaveAction action)
{
    if (manager_ == nullptr) {
        return fail(internal_error("MaintenanceService is not bound to a client"));
    }
    return manager_->write(dp::Network_Save, static_cast<std::uint8_t>(action));
}

}  // namespace fountainer
