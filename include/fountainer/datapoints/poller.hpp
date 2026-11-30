// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// DatapointPoller (concept §13): ONE scheduler instead of one timer per
// datapoint. Due points are batched per tick into a few dp_read (priority
// Polling); while a read is still in flight they are skipped, not stacked
// (§13.7), and missed cycles are not made up (§13.8). If nothing has been
// sent for a while, a Fountain keepalive (dp_read System_Uptime) goes out —
// the firmware counts only RECEIVED text frames against its 300 s idle
// timeout (§21.1). No own timer: the client calls tick(now) on the IO thread.
#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <fountainer/datapoints/manager.hpp>

namespace fountainer {

// Never reset.
struct PollStats {
    std::uint64_t cycles = 0;             // ticks with at least one request
    // Excluding keepalives.
    std::uint64_t requests = 0;
    std::uint64_t coalesced_points = 0;   // points sharing a request
    // Due points skipped because their previous read was still in flight.
    std::uint64_t skipped_inflight = 0;
    std::uint64_t missed_deadlines = 0;   // skipped cycles
    std::uint64_t keepalives = 0;
    // Keepalive failures are not counted.
    std::uint64_t failures = 0;
};

// Results land in the manager's cache (source PeriodicPoll). Thread-safe
// except for tick() (IO thread). The manager must outlive the poller, the
// poller its in-flight reads.
class DatapointPoller {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    // Starts stopped; only start()/start_defaults() activates polling.
    explicit DatapointPoller(DatapointManager& manager);
    ~DatapointPoller();
    DatapointPoller(const DatapointPoller&) = delete;
    DatapointPoller& operator=(const DatapointPoller&) = delete;

    // --- Configuration (allowed before or after start()) ---

    // May change the interval (once() becomes cyclic) and resets the timing
    // grid: on the next tick all entries are due.
    template <ReadableDatapoint... DP>
    void every(std::chrono::milliseconds interval, const DP&... datapoints)
    {
        (add(std::string(datapoints.name), interval), ...);
    }

    // Dynamic variant: unknown/unreadable names -> error, and then NO name
    // is added. Interval 0 = on every tick (approx. 100 ms).
    Status every(std::chrono::milliseconds interval,
                 const std::vector<std::string>& names);

    // Once after start() and after every reconnect resync.
    template <ReadableDatapoint... DP>
    void once(const DP&... datapoints)
    {
        (add_once(std::string(datapoints.name)), ...);
    }

    // Also once() entries; unknown entries are ignored.
    template <AnyDatapoint... DP>
    void disable(const DP&... datapoints)
    {
        (remove(std::string(datapoints.name)), ...);
    }

    // Poll-class defaults (Realtime 1 s, Status 5 s, Config 60 s, OnConnect
    // once; §13.3). Overwrites existing entries and calls start().
    void start_defaults();

    // Applies at the next start_defaults(), not to points already registered.
    void set_class_interval(PollClass poll_class, std::chrono::milliseconds interval);

    // 0 = off. Default 240 s — below the firmware's 300 s idle timeout.
    void set_keepalive(std::chrono::seconds interval);

    // Also lifts a pause; resets the timing grid (everything due at once).
    void start();
    // Schedule is kept; no keepalive either.
    void pause();
    // Does not start a stopped poller.
    void resume();
    // Schedule, once markers and statistics are kept.
    void stop();

    // true only if started AND not paused.
    [[nodiscard]] bool running() const noexcept;

    // After a reconnect: reset the timing grid, re-read OnConnect points.
    void on_reconnected();

    [[nodiscard]] PollStats stats() const;

    // On the IO thread; last_tx = last frame sent by the session. Reads the
    // due points in requests of at most 100 names; if nothing is due and
    // last_tx is too old, the keepalive goes out. Paused: no-op.
    void tick(TimePoint now, TimePoint last_tx);

    // For programming the client's timer; max() = nothing pending.
    [[nodiscard]] TimePoint next_deadline(TimePoint now) const;

private:
    void add(std::string name, std::chrono::milliseconds interval);
    void add_once(std::string name);
    void remove(const std::string& name);

    void send_keepalive();
    void send_poll_requests(const std::vector<std::string>& due);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fountainer
