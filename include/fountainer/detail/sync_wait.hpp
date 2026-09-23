// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// detail::sync_wait — DIE eine Implementierung des synchronen Wrappers um
// die asynchrone Kern-API (vorher viermal kopiert: Manager, Commands, Logs,
// RawProtocol).
//
// runner ist der BlockingRunner des Clients: er fuehrt die Arbeit auf dem
// IO-Thread aus und liefert einen Fehler, wenn er vom IO-Thread selbst
// gerufen wird (Deadlock-Schutz). start erhaelt eine Completion, die genau
// einmal mit dem Ergebnis gerufen werden MUSS (die Dispatcher-Garantie).
#pragma once

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include <fountainer/result.hpp>

namespace fountainer::detail {

using BlockingRunner = std::function<Status(std::function<void()>)>;

template <typename T, typename Start>
Result<T> sync_wait(const BlockingRunner& runner, Start&& start)
{
    if (!runner) {
        return fail(internal_error("service is not bound to a client"));
    }

    struct Shared {
        std::mutex mutex;
        std::condition_variable cv;
        std::optional<Result<T>> result;
    };
    auto shared = std::make_shared<Shared>();

    auto status = runner([shared, start = std::forward<Start>(start)]() mutable {
        start([shared](Result<T> value) {
            std::lock_guard lock(shared->mutex);
            shared->result = std::move(value);
            shared->cv.notify_all();
        });
    });
    if (!status) return fail(status.error());

    std::unique_lock lock(shared->mutex);
    shared->cv.wait(lock, [&] { return shared->result.has_value(); });
    return std::move(*shared->result);
}

}  // namespace fountainer::detail
