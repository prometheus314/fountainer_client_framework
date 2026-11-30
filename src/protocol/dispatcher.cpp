// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementation of the RequestDispatcher: queue, priorities, rate budget,
// deadlines.
#include "fountainer/protocol/dispatcher.hpp"

#include <algorithm>
#include <utility>

#include "fountainer/protocol/fountain_messages.hpp"

namespace fountainer::protocol {

// The token bucket starts full (burst) so the first requests after start
// go out without waiting.
RequestDispatcher::RequestDispatcher(EncodeAndSend send, RateBudget budget,
                                     std::chrono::milliseconds default_timeout)
    : send_(std::move(send)),
      budget_(budget),
      default_timeout_(default_timeout),
      tokens_(budget.burst)
{
}

void RequestDispatcher::set_warning_handler(WarningHandler handler)
{
    warning_ = std::move(handler);
}

void RequestDispatcher::complete(std::vector<ResponseHandler>& handlers,
                                 const Result<nlohmann::json>& result)
{
    // Take a copy and clear BEFORE calling: a handler may submit new
    // requests in the callback.
    auto taken = std::move(handlers);
    handlers.clear();
    for (auto& handler : taken) {
        if (handler) handler(result);
    }
}

void RequestDispatcher::submit(RequestSpec spec, ResponseHandler handler,
                               TimePoint now)
{
    metrics_.submitted++;
    const auto timeout = spec.timeout.value_or(default_timeout_);

    // Coalescing: attach to an identical, not yet sent request instead of
    // creating a second one (concept §13.7).
    if (!spec.coalesce_key.empty()) {
        const auto it = std::find_if(
            queue_.begin(), queue_.end(), [&](const Waiting& waiting) {
                return waiting.spec.coalesce_key == spec.coalesce_key;
            });
        if (it != queue_.end()) {
            it->handlers.push_back(std::move(handler));
            // The more urgent priority wins.
            if (spec.priority < it->spec.priority) it->spec.priority = spec.priority;
            it->deadline = std::max(it->deadline, now + timeout);
            metrics_.coalesced++;
            return;
        }
    }

    // New entry; the sequence number records the FIFO order within a
    // priority.
    Waiting waiting;
    waiting.deadline = now + timeout;
    waiting.sequence = ++sequence_;
    waiting.handlers.push_back(std::move(handler));
    waiting.spec = std::move(spec);
    queue_.push_back(std::move(waiting));

    // Try immediately — with budget available a request costs no latency.
    tick(now);
}

// The first call only sets the time anchor.
void RequestDispatcher::refill(TimePoint now)
{
    if (!refill_initialised_) {
        last_refill_ = now;
        refill_initialised_ = true;
        return;
    }
    const auto elapsed = std::chrono::duration<double>(now - last_refill_).count();
    if (elapsed <= 0.0) return;
    last_refill_ = now;
    tokens_ = std::min(budget_.burst,
                       tokens_ + elapsed * budget_.requests_per_second);
}

void RequestDispatcher::drain()
{
    if (!sending_enabled_ || draining_) return;

    // A handler may submit new requests in the callback; the outer
    // drain() clears them afterwards (no recursive sending).
    draining_ = true;
    struct Guard {
        bool& flag;
        ~Guard() { flag = false; }
    } guard{draining_};

    while (!queue_.empty() && pending_.size() < budget_.max_in_flight) {
        if (tokens_ < 1.0) {
            metrics_.rate_limit_deferrals++;
            return;
        }

        // Strict priority, FIFO within a priority.
        const auto next = std::min_element(
            queue_.begin(), queue_.end(), [](const Waiting& a, const Waiting& b) {
                if (a.spec.priority != b.spec.priority) {
                    return a.spec.priority < b.spec.priority;
                }
                return a.sequence < b.sequence;
            });

        Waiting waiting = std::move(*next);
        queue_.erase(next);

        // Send errors (not connected, frame too large, ...) go to the
        // handlers immediately; no token is consumed and no retry is
        // attempted.
        auto sent = send_(waiting.spec);
        if (!sent) {
            metrics_.send_failures++;
            const Result<nlohmann::json> failure{unexpected_t{sent.error()}};
            complete(waiting.handlers, failure);
            continue;
        }

        tokens_ -= 1.0;
        metrics_.sent++;
        Pending pending;
        pending.type = waiting.spec.type;
        pending.handlers = std::move(waiting.handlers);
        // The deadline remains the total budget from submit() on; waiting
        // in the queue does NOT extend it (the application was promised a
        // response time, not a send time).
        pending.deadline = waiting.deadline;
        pending_.emplace(std::move(*sent), std::move(pending));
    }
}

void RequestDispatcher::tick(TimePoint now)
{
    refill(now);

    // Take expired entries out of both containers FIRST and only then call
    // the handlers: a timeout handler may submit new requests, and submit()
    // calls tick() recursively. If the handlers already ran during the
    // iteration, the nested tick() would see the entry again or invalidate
    // the iterators of the outer loop.
    struct Expired {
        std::string type;
        std::vector<ResponseHandler> handlers;
    };
    std::vector<Expired> expired;

    // 1) Waiting requests whose budget expired before they were even sent.
    for (auto it = queue_.begin(); it != queue_.end();) {
        if (it->deadline <= now) {
            expired.push_back({it->spec.type, std::move(it->handlers)});
            it = queue_.erase(it);
        } else {
            ++it;
        }
    }

    // 2) Open requests without a response.
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (it->second.deadline <= now) {
            expired.push_back(
                {std::move(it->second.type), std::move(it->second.handlers)});
            it = pending_.erase(it);
        } else {
            ++it;
        }
    }

    // 3) Only now report; both containers are consistent.
    metrics_.timeouts += expired.size();
    for (auto& entry : expired) {
        const Result<nlohmann::json> failure{
            unexpected_t{timeout_error(entry.type)}};
        complete(entry.handlers, failure);
    }

    drain();
}

bool RequestDispatcher::on_message(const nlohmann::json& message)
{
    const std::string in_reply_to = message.value("in_reply_to", std::string{});
    if (in_reply_to.empty()) return false;

    const auto it = pending_.find(in_reply_to);
    if (it == pending_.end()) {
        // Late straggler after a timeout — not an error, but make it
        // visible.
        if (warning_) {
            warning_("response for an unknown or expired request",
                     message.value("type", std::string{}));
        }
        return true;   // consumed: it is definitely not a spontaneous event
    }

    const std::string type = message.value("type", std::string{});
    const MessageMeta* request_meta = find_meta(it->second.type);

    // Remove the entry BEFORE the handlers run: they may submit new
    // requests, and a duplicate response no longer finds anything.
    auto handlers = std::move(it->second.handlers);
    const std::string request_type = it->second.type;
    pending_.erase(it);

    if (request_meta != nullptr && !request_meta->accepts_response(type)) {
        // The response type is enforced (concept §4 D) — otherwise wrongly
        // correlated messages slip into the domain layer unnoticed.
        metrics_.unexpected_responses++;
        if (warning_) warning_("unexpected response type for " + request_type, type);
        Error error = protocol_error(ErrorCode::UnexpectedResponseType,
                                     request_type + " was answered with '" + type +
                                         "'");
        error.operation = request_type;
        const Result<nlohmann::json> failure{unexpected_t{std::move(error)}};
        complete(handlers, failure);
        return true;
    }

    // Success only means "response of the matching type received" — a
    // status "rejected" from the device also arrives here as success.
    metrics_.completed++;
    const Result<nlohmann::json> success{message};
    complete(handlers, success);
    return true;
}

// Both containers are cleared first so handlers can safely queue new
// requests; these are no longer affected by the error.
void RequestDispatcher::fail_all(const Error& error)
{
    auto pending = std::exchange(pending_, {});
    auto queue = std::exchange(queue_, {});

    metrics_.disconnect_failures += pending.size() + queue.size();

    const Result<nlohmann::json> failure{unexpected_t{error}};
    for (auto& [msg_id, entry] : pending) {
        (void)msg_id;
        complete(entry.handlers, failure);
    }
    for (auto& entry : queue) {
        complete(entry.handlers, failure);
    }
}

DispatcherMetrics RequestDispatcher::metrics() const
{
    DispatcherMetrics out = metrics_;
    out.in_flight = pending_.size();
    out.queued = queue_.size();
    return out;
}

}  // namespace fountainer::protocol
