// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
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

#include <fountainer/protocol/dispatcher.hpp>
#include <fountainer/result.hpp>

namespace fountainer {

// target_state ist case-sensitiv ("On", nicht "on") — command_protocol_map.
enum class FountainState { On, Off, Auto, Manual };

std::string_view to_string(FountainState state) noexcept;

enum class CommandStatus { Applied, Rejected };

struct CommandResult {
    std::string command;
    CommandStatus status = CommandStatus::Rejected;
    // "unknown_command" (Mapping fehlgeschlagen) oder "not_permitted"
    // (Geraetelogik lehnt ab, z. B. gelatchter Pumpen-Fault).
    std::optional<std::string> error;

    [[nodiscard]] bool applied() const noexcept
    {
        return status == CommandStatus::Applied;
    }
};

// Ein Schritt der Einschaltdauer entspricht 30 s Firmware-seitig.
inline constexpr std::chrono::seconds kTurnOnStep{30};

class CommandService {
public:
    using SubmitFn =
        std::function<void(protocol::RequestSpec, protocol::ResponseHandler)>;
    using BlockingRunner = std::function<Status(std::function<void()>)>;
    using Completion = std::function<void(Result<CommandResult>)>;

    void bind(SubmitFn submit, BlockingRunner runner);

    // --- synchron (nicht vom IO-Thread) ---
    Result<CommandResult> set_state(FountainState state);
    // Wird auf ganze 30-s-Schritte aufgerundet; 0 ist ein Fehler.
    Result<CommandResult> turn_on_for(std::chrono::seconds duration);
    Result<CommandResult> restart_pump();
    Result<CommandResult> reboot();

    // --- asynchron ---
    void async_set_state(FountainState state, Completion completion);
    void async_turn_on_for(std::chrono::seconds duration, Completion completion);
    void async_restart_pump(Completion completion);
    void async_reboot(Completion completion);

    // Roh-Zugang fuer Werkzeuge; validiert nur, dass command nicht leer ist.
    void async_raw(std::string command, std::optional<std::string> target_state,
                   std::optional<std::uint32_t> duration_steps,
                   protocol::OperationPriority priority, Completion completion);

    Result<CommandResult> raw(std::string command,
                              std::optional<std::string> target_state,
                              std::optional<std::uint32_t> duration_steps,
                              protocol::OperationPriority priority =
                                  protocol::OperationPriority::InteractiveControl);

private:
    Result<CommandResult> run(std::function<void(Completion)> operation);

    SubmitFn submit_;
    BlockingRunner runner_;
};

}  // namespace fountainer
