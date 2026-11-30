// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementierung des CommandService: typisierte Kommandos -> command-Requests.
#include "fountainer/commands.hpp"

#include "fountainer/detail/sync_wait.hpp"

#include <limits>

namespace fountainer {

namespace {

// Uebersetzt den Body von command_result in ein CommandResult. Nur
// "status":"applied" zaehlt als Erfolg; fehlender oder anderer Status ist
// eine Ablehnung (Ergebnis, kein Error). Ein String-Feld "error" wird als
// Ablehnungsgrund uebernommen. Falsch typisierte Antwort -> MalformedMessage.
Result<CommandResult> parse_command_result(const std::string& command,
                                           const nlohmann::json& response)
{
    CommandResult result;
    result.command = command;
    try {
        result.status = response.value("status", std::string{}) == "applied"
                            ? CommandStatus::Applied
                            : CommandStatus::Rejected;
    } catch (const nlohmann::json::exception& e) {
        return fail(protocol_error(ErrorCode::MalformedMessage,
                                   std::string("malformed command_result: ") +
                                       e.what()));
    }
    if (const auto it = response.find("error");
        it != response.end() && it->is_string()) {
        result.error = it->get<std::string>();
    }
    return result;
}

}  // namespace

// Liefert exakt die case-sensitiven Wire-Strings der Firmware. Ein Wert
// ausserhalb des Enums faellt auf "Off" zurueck — die sichere Richtung,
// falls das Ergebnis doch gesendet wird.
std::string_view to_string(FountainState state) noexcept
{
    switch (state) {
    case FountainState::On:     return "On";
    case FountainState::Off:    return "Off";
    case FountainState::Auto:   return "Auto";
    case FountainState::Manual: return "Manual";
    }
    return "Off";
}

// Setzt die Bruecken zur Session ohne Sperre — einmalig, bevor Kommandos
// laufen.
void CommandService::bind(SubmitFn submit, BlockingRunner runner)
{
    submit_ = std::move(submit);
    runner_ = std::move(runner);
}

// Gemeinsamer Kern aller Kommandos: baut den command-Request (optionale
// Felder nur, wenn gesetzt) und uebersetzt command_result in ein
// CommandResult. Ein leerer Kommandoname wird sofort im Aufrufer-Thread
// abgelehnt. Die Antwort-Lambda haelt nur Kopien (kein this), der Service
// muss die Antwort also nicht ueberleben.
void CommandService::async_raw(std::string command,
                               std::optional<std::string> target_state,
                               std::optional<std::uint32_t> duration_steps,
                               protocol::OperationPriority priority,
                               Completion completion)
{
    if (command.empty()) {
        completion(fail(validation_error(ErrorCode::ConstraintViolation,
                                         "command must not be empty")));
        return;
    }

    protocol::RequestSpec spec;
    spec.type = "command";
    spec.body = {{"command", command}};
    if (target_state) spec.body["target_state"] = *target_state;
    if (duration_steps) spec.body["duration_steps"] = *duration_steps;
    spec.priority = priority;

    // Transportfehler durchreichen, sonst die Antwort uebersetzen; die
    // Completion laeuft in beiden Faellen genau einmal.
    submit_(std::move(spec),
            [command, completion = std::move(completion)](
                Result<nlohmann::json> response) {
                if (!response) {
                    completion(fail(response.error()));
                    return;
                }
                completion(parse_command_result(command, *response));
            });
}

// Kommando set_state mit dem Zielzustand als target_state; die Prioritaet
// haengt vom Zustand ab.
void CommandService::async_set_state(FountainState state, Completion completion)
{
    // Ein Off ist Sicherheitsbedienung und darf nie hinter Polling stehen.
    const auto priority = state == FountainState::Off
                              ? protocol::OperationPriority::SafetyControl
                              : protocol::OperationPriority::InteractiveControl;
    async_raw("set_state", std::string(to_string(state)), std::nullopt, priority,
              std::move(completion));
}

// Kommando turn_on_duration: rechnet die Dauer in 30-s-Schritte um (1..30 s
// -> 1 Schritt, 31 s -> 2). Dauer <= 0 wird ohne Request mit OutOfRange
// abgelehnt, die Completion laeuft dann im Aufrufer-Thread.
void CommandService::async_turn_on_for(std::chrono::seconds duration,
                                       Completion completion)
{
    if (duration <= std::chrono::seconds::zero()) {
        completion(fail(validation_error(ErrorCode::OutOfRange,
                                         "turn_on duration must be positive")));
        return;
    }
    // Aufrunden auf ganze 30-s-Schritte (Konzept §15.1). Die Schrittzahl
    // geht als 32-Bit-Wert ans Geraet: groessere Dauern liefen still ueber.
    const auto step_count =
        (duration + kTurnOnStep - std::chrono::seconds(1)) / kTurnOnStep;
    if (step_count > std::numeric_limits<std::uint32_t>::max()) {
        completion(fail(validation_error(ErrorCode::OutOfRange,
                                         "turn_on duration is too long")));
        return;
    }
    const auto steps = static_cast<std::uint32_t>(step_count);
    async_raw("turn_on_duration", std::nullopt, steps,
              protocol::OperationPriority::InteractiveControl, std::move(completion));
}

// Kommando "restart" ohne Parameter, interaktive Prioritaet.
void CommandService::async_restart_pump(Completion completion)
{
    async_raw("restart", std::nullopt, std::nullopt,
              protocol::OperationPriority::InteractiveControl, std::move(completion));
}

// Kommando "reboot" ohne Parameter, interaktive Prioritaet.
void CommandService::async_reboot(Completion completion)
{
    async_raw("reboot", std::nullopt, std::nullopt,
              protocol::OperationPriority::InteractiveControl, std::move(completion));
}

// Fuehrt operation ueber den BlockingRunner auf dem IO-Thread aus und
// blockiert bis zur Completion. Ungebunden -> Internal; vom IO-Thread
// gerufen liefert der Runner einen Fehler statt zu verklemmen.
Result<CommandResult> CommandService::run(std::function<void(Completion)> operation)
{
    return detail::sync_wait<CommandResult>(runner_, std::move(operation));
}

// Die folgenden synchronen Varianten verpacken jeweils ihr async_-
// Gegenstueck in run(). Die Lambdas halten this; das ist unkritisch, weil
// der Aufrufer bis zum Ergebnis blockiert. Hier: Roh-Kommando.
Result<CommandResult> CommandService::raw(std::string command,
                                          std::optional<std::string> target_state,
                                          std::optional<std::uint32_t> duration_steps,
                                          protocol::OperationPriority priority)
{
    return run([this, command = std::move(command), target_state, duration_steps,
                priority](Completion done) mutable {
        async_raw(std::move(command), std::move(target_state), duration_steps,
                  priority, std::move(done));
    });
}

// Blockierende Variante von async_set_state.
Result<CommandResult> CommandService::set_state(FountainState state)
{
    return run([this, state](Completion done) { async_set_state(state, std::move(done)); });
}

// Blockierende Variante von async_turn_on_for (inkl. OutOfRange-Pruefung).
Result<CommandResult> CommandService::turn_on_for(std::chrono::seconds duration)
{
    return run([this, duration](Completion done) {
        async_turn_on_for(duration, std::move(done));
    });
}

// Blockierende Variante von async_restart_pump.
Result<CommandResult> CommandService::restart_pump()
{
    return run([this](Completion done) { async_restart_pump(std::move(done)); });
}

// Blockierende Variante von async_reboot.
Result<CommandResult> CommandService::reboot()
{
    return run([this](Completion done) { async_reboot(std::move(done)); });
}

}  // namespace fountainer
