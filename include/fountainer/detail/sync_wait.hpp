// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// detail::sync_wait — the single implementation of the synchronous wrapper
// around the asynchronous core API.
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

// Blocks until completion delivers the result. Empty runner -> Internal; if
// the runner refuses (call from the IO thread), its error is returned.
// No timeout of its own: the completion must be guaranteed to arrive.
template <typename T, typename Start>
Result<T> sync_wait(const BlockingRunner& runner, Start&& start)
{
    if (!runner) {
        return fail(internal_error("service is not bound to a client"));
    }

    // Held by shared_ptr so that it survives a late completion.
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
