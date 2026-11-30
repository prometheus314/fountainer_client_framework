// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Command API (concept §15): typed operations instead of wire strings.
// Firmware contract (command.c / task_com.c): set_state{On,Off,Auto,Manual},
// turn_on_duration(duration_steps of 30 s each), restart, reboot. Diagnostics
// (wd_fault, link_fault) deliberately live in the MaintenanceService.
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

// target_state is case-sensitive ("On", not "on") — command_protocol_map.
enum class FountainState { On, Off, Auto, Manual };

std::string_view to_string(FountainState state) noexcept;

// Applied only for "status":"applied"; everything else counts as Rejected.
enum class CommandStatus { Applied, Rejected };

struct CommandResult {
    std::string command;
    CommandStatus status = CommandStatus::Rejected;
    // "unknown_command" (mapping failed) or "not_permitted" (device logic
    // refuses, e.g. a latched pump fault).
    std::optional<std::string> error;

    [[nodiscard]] bool applied() const noexcept
    {
        return status == CommandStatus::Applied;
    }
};

inline constexpr std::chrono::seconds kTurnOnStep{30};

// Before bind() the synchronous methods return Internal; the async_ variants
// may only be called after bind().
class CommandService {
public:
    using SubmitFn = detail::SubmitFn;
    using BlockingRunner = detail::BlockingRunner;
    // Invoked exactly once: on the IO thread, or directly on the calling
    // thread for input errors detected locally.
    using Completion = std::function<void(Result<CommandResult>)>;

    void bind(SubmitFn submit, BlockingRunner runner);

    // All variants: transport errors/timeouts come back as an Error; a
    // rejection by the device is a CommandResult with applied() == false.
    // set_state(Off) runs with priority SafetyControl.

    // Synchronous: do not call from the IO thread.
    Result<CommandResult> set_state(FountainState state);
    // Rounded up to whole 30 s steps; duration <= 0 -> OutOfRange without
    // network.
    Result<CommandResult> turn_on_for(std::chrono::seconds duration);
    Result<CommandResult> restart_pump();
    // The result only reports that the device accepted the command.
    Result<CommandResult> reboot();

    void async_set_state(FountainState state, Completion completion);
    void async_turn_on_for(std::chrono::seconds duration, Completion completion);
    void async_restart_pump(Completion completion);
    void async_reboot(Completion completion);

    // Raw access for tools; only validates that command is not empty.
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
