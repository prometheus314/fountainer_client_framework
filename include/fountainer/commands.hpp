// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Command-API (Konzept §15). Wire-Strings ("set_state", "Off", 30-s-Steps)
// gehoeren nicht in Anwendungscode — hier stehen typisierte Operationen.
//
// Firmware-Vertrag (command.c / task_com.c):
//   set_state{On,Off,Auto,Manual} · turn_on_duration(duration_steps á 30 s)
//   restart · reboot — plus Diagnose (wd_fault, link_fault) im
//   MaintenanceService, bewusst NICHT hier.
#pragma once

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include <fountainer/detail/service_binding.hpp>
#include <fountainer/protocol/dispatcher.hpp>
#include <fountainer/result.hpp>

namespace fountainer {

// target_state ist case-sensitiv ("On", nicht "on") — command_protocol_map.
enum class FountainState { On, Off, Auto, Manual };

// Wire-Wert fuer target_state ("On", "Off", "Auto", "Manual").
std::string_view to_string(FountainState state) noexcept;

// Ausgang eines Kommandos laut command_result: Applied nur bei
// "status":"applied", jeder andere oder fehlende Status gilt als Rejected.
enum class CommandStatus { Applied, Rejected };

// Antwort des Geraets auf ein command. command ist der gesendete
// Kommandoname; error ist nur gesetzt, wenn das Geraet einen Grund nennt.
struct CommandResult {
    std::string command;
    CommandStatus status = CommandStatus::Rejected;
    // "unknown_command" (Mapping fehlgeschlagen) oder "not_permitted"
    // (Geraetelogik lehnt ab, z. B. gelatchter Pumpen-Fault).
    std::optional<std::string> error;

    // true, wenn das Geraet das Kommando uebernommen hat.
    [[nodiscard]] bool applied() const noexcept
    {
        return status == CommandStatus::Applied;
    }
};

// Ein Schritt der Einschaltdauer entspricht 30 s Firmware-seitig.
inline constexpr std::chrono::seconds kTurnOnStep{30};

// Typisierte Geraetekommandos (command-Request -> command_result). Vor
// bind() liefern die synchronen Methoden Internal; die async_-Varianten
// duerfen erst nach bind() gerufen werden.
class CommandService {
public:
    // Bruecke zur Session bzw. zum IO-Thread (siehe service_binding.hpp).
    using SubmitFn = detail::SubmitFn;
    using BlockingRunner = detail::BlockingRunner;
    // Wird genau einmal gerufen: auf dem IO-Thread, bei lokal erkannten
    // Eingabefehlern direkt im aufrufenden Thread.
    using Completion = std::function<void(Result<CommandResult>)>;

    // Verdrahtung durch den Client bzw. Tests; einmalig vor der Nutzung.
    void bind(SubmitFn submit, BlockingRunner runner);

    // Alle Varianten: Transportfehler/Timeout kommen als Error; eine
    // Ablehnung durch das Geraet ist ein CommandResult mit applied() == false.
    // set_state(Off) laeuft mit Prioritaet SafetyControl.

    // --- synchron (nicht vom IO-Thread) ---
    // Betriebsart setzen (Kommando set_state mit target_state).
    Result<CommandResult> set_state(FountainState state);
    // Wird auf ganze 30-s-Schritte aufgerundet; 0 ist ein Fehler.
    // (Kommando turn_on_duration; Dauer <= 0 -> OutOfRange ohne Netzwerk.)
    Result<CommandResult> turn_on_for(std::chrono::seconds duration);
    // Kommando "restart" der Firmware.
    Result<CommandResult> restart_pump();
    // Kommando "reboot" (Neustart des Geraets). Das Ergebnis meldet nur die
    // Annahme des Kommandos durch das Geraet.
    Result<CommandResult> reboot();

    // --- asynchron ---
    // Gegenstuecke zu den synchronen Methoden; Ergebnis ueber completion.

    // Betriebsart setzen; Off laeuft mit Prioritaet SafetyControl.
    void async_set_state(FountainState state, Completion completion);
    // Zeitlich begrenzt einschalten, aufgerundet auf 30-s-Schritte; Dauer
    // <= 0 -> OutOfRange direkt im aufrufenden Thread.
    void async_turn_on_for(std::chrono::seconds duration, Completion completion);
    // Kommando "restart" der Firmware.
    void async_restart_pump(Completion completion);
    // Kommando "reboot" (Neustart des Geraets).
    void async_reboot(Completion completion);

    // Roh-Zugang fuer Werkzeuge; validiert nur, dass command nicht leer ist.
    void async_raw(std::string command, std::optional<std::string> target_state,
                   std::optional<std::uint32_t> duration_steps,
                   protocol::OperationPriority priority, Completion completion);

    // Synchrone Variante von async_raw() (nicht vom IO-Thread).
    Result<CommandResult> raw(std::string command,
                              std::optional<std::string> target_state,
                              std::optional<std::uint32_t> duration_steps,
                              protocol::OperationPriority priority =
                                  protocol::OperationPriority::InteractiveControl);

private:
    // Blockierender Wrapper (detail::sync_wait) um eine async_-Operation.
    Result<CommandResult> run(std::function<void(Completion)> operation);

    SubmitFn submit_;
    BlockingRunner runner_;
};

}  // namespace fountainer
