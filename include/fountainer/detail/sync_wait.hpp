// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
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

#include <fountainer/detail/service_binding.hpp>
#include <fountainer/result.hpp>

namespace fountainer::detail {

// Fuehrt start(completion) ueber runner aus und blockiert den Aufrufer, bis
// completion das Ergebnis liefert. Leerer runner -> Internal; lehnt der
// runner ab (z. B. Aufruf vom IO-Thread), kommt dessen Fehler zurueck.
// Kein eigenes Timeout: die Completion muss garantiert kommen.
template <typename T, typename Start>
Result<T> sync_wait(const BlockingRunner& runner, Start&& start)
{
    if (!runner) {
        return fail(internal_error("service is not bound to a client"));
    }

    // Uebergabepunkt zwischen IO-Thread (schreibt result) und Aufrufer
    // (wartet). Per shared_ptr gehalten, damit er eine spaete Completion
    // ueberlebt.
    struct Shared {
        std::mutex mutex;
        std::condition_variable cv;
        std::optional<Result<T>> result;
    };
    auto shared = std::make_shared<Shared>();

    // Auf dem IO-Thread: Operation starten; ihre Completion legt das
    // Ergebnis ab und weckt den wartenden Aufrufer.
    auto status = runner([shared, start = std::forward<Start>(start)]() mutable {
        start([shared](Result<T> value) {
            std::lock_guard lock(shared->mutex);
            shared->result = std::move(value);
            shared->cv.notify_all();
        });
    });
    if (!status) return fail(status.error());

    // Blockieren, bis die Completion das Ergebnis abgelegt hat.
    std::unique_lock lock(shared->mutex);
    shared->cv.wait(lock, [&] { return shared->result.has_value(); });
    return std::move(*shared->result);
}

}  // namespace fountainer::detail
