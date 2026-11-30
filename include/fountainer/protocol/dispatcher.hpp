// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// RequestDispatcher (concept §20): deadline and allowed response types PER
// request, priorities (a pump-off never waits behind the polling queue), a
// rate budget below the firmware limit (5 frames/s, 3 strikes in 10 s kill
// the session — local_rate_limit.h) and clean draining on disconnect.
// No Asio: the clock comes in via tick(now) (testable with a fake clock).
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include <fountainer/result.hpp>

namespace fountainer::protocol {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

// Smaller value = more important.
enum class OperationPriority : std::uint8_t {
    SafetyControl = 0,      // set_state(Off), emergency stop
    InteractiveControl,     // dp_write, command by the user
    InteractiveRead,        // read() by the user
    LogTransfer,            // log_read/log_read_prev
    Polling,                // DatapointPoller
    Background,             // Keepalive, Resync
};

struct RequestSpec {
    std::string type;                            // "dp_read", "dp_write", ...
    nlohmann::json body = nlohmann::json::object();

    // Total budget from submit(); nullopt = the dispatcher's default.
    std::optional<std::chrono::milliseconds> timeout;
    OperationPriority priority = OperationPriority::InteractiveRead;

    // Is merged with a waiting request with the same key.
    std::string coalesce_key;
};

// Success = response received (including "rejected"!). Error = timeout,
// disconnect, transport error, unexpected response type.
using ResponseHandler = std::function<void(Result<nlohmann::json>)>;

// Leave headroom for writes, commands, log pull and retries (concept §13.5).
struct RateBudget {
    // Token bucket: refill rate and capacity (starts full).
    double requests_per_second = 4.0;
    double burst = 8.0;
    // Maximum number of sent requests whose response is still outstanding.
    std::size_t max_in_flight = 4;
};

// in_flight/queued are point-in-time values, the rest counts since creation.
struct DispatcherMetrics {
    std::uint64_t submitted = 0;
    std::uint64_t sent = 0;
    std::uint64_t completed = 0;
    std::uint64_t timeouts = 0;
    std::uint64_t send_failures = 0;
    // Open and waiting requests aborted by fail_all().
    std::uint64_t disconnect_failures = 0;
    // submit() calls that were attached to a waiting request.
    std::uint64_t coalesced = 0;
    // Send attempts waiting for a later tick() for lack of tokens.
    std::uint64_t rate_limit_deferrals = 0;
    std::uint64_t unexpected_responses = 0;
    std::size_t in_flight = 0;
    std::size_t queued = 0;
};

// Not thread-safe: call all methods on one thread. Handlers run synchronously
// from submit()/on_message()/tick()/fail_all() and may submit new requests
// while doing so.
class RequestDispatcher {
public:
    // Encodes and sends; returns the msg_id. Provided by the ControllerSession.
    using EncodeAndSend = std::function<Result<std::string>(const RequestSpec&)>;
    // (reason, message type): late response or unexpected response type.
    using WarningHandler = std::function<void(std::string reason, std::string type)>;

    explicit RequestDispatcher(
        EncodeAndSend send, RateBudget budget = {},
        std::chrono::milliseconds default_timeout = std::chrono::milliseconds{10000});

    void set_warning_handler(WarningHandler handler);
    // The current token level is not adjusted.
    void set_budget(RateBudget budget) { budget_ = budget; }
    // Only affects requests submitted later.
    void set_default_timeout(std::chrono::milliseconds timeout)
    {
        default_timeout_ = timeout;
    }

    // The handler is ALWAYS called exactly once (also on timeout, disconnect,
    // cancel). A non-empty coalesce_key attaches it to a waiting request with
    // the same key; type and body of the new call are then discarded, and the
    // more urgent priority wins.
    void submit(RequestSpec spec, ResponseHandler handler, TimePoint now);

    // false ⇒ unsolicited event, belongs to the session. Every message with
    // in_reply_to counts as consumed, even a straggler (warning only). A
    // response type not allowed by the META yields UnexpectedResponseType.
    bool on_message(const nlohmann::json& message);

    // Check deadlines and send waiting requests within the budget.
    void tick(TimePoint now);

    // Connection lost: fail all open and waiting requests.
    void fail_all(const Error& error);

    // E.g. during the handshake. Waiting requests stay in the queue; their
    // deadline keeps running.
    void set_sending_enabled(bool enabled) { sending_enabled_ = enabled; }

    [[nodiscard]] DispatcherMetrics metrics() const;
    [[nodiscard]] std::size_t in_flight() const noexcept { return pending_.size(); }
    [[nodiscard]] std::size_t queued() const noexcept { return queue_.size(); }

private:
    struct Waiting {
        RequestSpec spec;
        std::vector<ResponseHandler> handlers;   // >1 after coalescing
        TimePoint deadline;
        std::uint64_t sequence;                  // FIFO within a priority
    };

    struct Pending {
        std::string type;
        std::vector<ResponseHandler> handlers;
        TimePoint deadline;
    };

    void refill(TimePoint now);
    // By priority (FIFO per level), while tokens and max_in_flight allow.
    void drain();
    // Clears the list before the call (reentrant).
    static void complete(std::vector<ResponseHandler>& handlers,
                         const Result<nlohmann::json>& result);

    EncodeAndSend send_;
    RateBudget budget_;
    std::chrono::milliseconds default_timeout_;
    WarningHandler warning_;

    std::vector<Waiting> queue_;                 // small; strictly priority-
                                                 // sorted on removal
    std::map<std::string, Pending> pending_;     // msg_id -> open request
    std::uint64_t sequence_ = 0;

    double tokens_ = 0.0;
    TimePoint last_refill_{};
    bool refill_initialised_ = false;
    bool sending_enabled_ = true;
    bool draining_ = false;

    DispatcherMetrics metrics_{};
};

}  // namespace fountainer::protocol
