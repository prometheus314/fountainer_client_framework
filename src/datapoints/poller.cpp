// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementation of the DatapointPoller: time grid, coalescing, keepalive.
#include "fountainer/datapoints/poller.hpp"

#include <algorithm>
#include <mutex>

#include "fountainer/logging/logger.hpp"

namespace fountainer {

namespace {

constexpr const char* kLogCat = "POLLER";

// A dp_read request must stay below the 4096 B frame limit; with names of
// up to 25 characters, 100 names ≈ 2.8 KB — conservative, and almost
// always enough for the full catalog in one cycle.
constexpr std::size_t kMaxNamesPerRequest = 100;

}  // namespace

// Everything except manager is protected by mutex: configuration comes
// from application threads, tick() and the response callbacks run on the
// IO thread.
struct DatapointPoller::Impl {
    DatapointManager& manager;

    // For once entries interval and next_due are meaningless.
    struct Entry {
        std::chrono::milliseconds interval{};
        TimePoint next_due{};
        // A request for this point is in flight (then no second one).
        bool in_flight = false;
        bool once = false;       // OnConnect: once per (re)start
        // Set on sending, not only on a successful response.
        bool once_done = false;
    };

    mutable std::mutex mutex;
    std::map<std::string, Entry> entries;
    std::map<PollClass, std::chrono::milliseconds> class_intervals = {
        {PollClass::Realtime, std::chrono::milliseconds(1000)},
        {PollClass::Status, std::chrono::milliseconds(5000)},
        {PollClass::Config, std::chrono::milliseconds(60000)},
    };
    std::chrono::seconds keepalive{240};
    // Polling only happens when running && !paused.
    bool running = false;
    bool paused = false;
    bool raster_dirty = true;   // rebuild grid after start()/resume()/reconnect
    // Diagnostic counters; modify only under mutex (stats() reads in parallel).
    PollStats stats{};

    explicit Impl(DatapointManager& m) : manager(m) {}

    // Caller must hold mutex. in_flight is cleared as well — responses to
    // requests still in flight merely reset it again later.
    void reset_raster(TimePoint now)
    {
        for (auto& [name, entry] : entries) {
            (void)name;
            entry.next_due = now;
            entry.in_flight = false;
            if (entry.once) entry.once_done = false;
        }
        raster_dirty = false;
    }

    // Caller must hold mutex (applies to all helpers up to collect_due()).
    bool active() const { return running && !paused; }

    void schedule_cyclic(std::string name, std::chrono::milliseconds interval)
    {
        auto& entry = entries[std::move(name)];
        entry.interval = interval;
        entry.once = false;
    }

    void schedule_once(std::string name)
    {
        auto& entry = entries[std::move(name)];
        entry.once = true;
        entry.once_done = false;
    }

    // If the previous read is still running, the point is skipped and
    // counted — no backlog (§13.7): the running request covers the value.
    void claim(const std::string& name, Entry& entry, std::vector<std::string>& due)
    {
        if (entry.in_flight) {
            stats.skipped_inflight++;
            return;
        }
        due.push_back(name);
        entry.in_flight = true;
    }

    // The deadline comes from the GRID, not from now; missed cycles are
    // counted and skipped rather than caught up (§13.8). Interval <= 0
    // means "on every tick" (and avoids the division by 0).
    TimePoint advance(const Entry& entry, TimePoint now)
    {
        if (entry.interval <= std::chrono::milliseconds::zero()) return now;
        const auto next = entry.next_due + entry.interval;
        if (next > now) return next;
        const auto skipped = (now - entry.next_due) / entry.interval;
        stats.missed_deadlines += static_cast<std::uint64_t>(skipped);
        return entry.next_due + (skipped + 1) * entry.interval;
    }

    std::vector<std::string> collect_due(TimePoint now)
    {
        std::vector<std::string> due;
        for (auto& [name, entry] : entries) {
            // One-shot points: exactly one attempt per grid restart.
            if (entry.once) {
                if (!entry.once_done && !entry.in_flight) {
                    due.push_back(name);
                    entry.in_flight = true;
                    entry.once_done = true;
                }
                continue;
            }
            if (entry.next_due > now) continue;
            claim(name, entry, due);
            entry.next_due = advance(entry, now);
        }
        return due;
    }

    // Releases the points again, successful or not; names removed in the
    // meantime are skipped.
    void on_poll_response(const std::vector<std::string>& names,
                          const Result<DatapointSnapshot>& result)
    {
        std::lock_guard lock(mutex);
        for (const auto& name : names) {
            const auto it = entries.find(name);
            if (it != entries.end()) it->second.in_flight = false;
        }
        if (!result) {
            stats.failures++;
            log::debug(kLogCat, "poll read failed: " + result.error().to_string());
        }
    }
};

DatapointPoller::DatapointPoller(DatapointManager& manager)
    : impl_(std::make_unique<Impl>(manager))
{
}

// Defined here because Impl is only complete in this file.
DatapointPoller::~DatapointPoller() = default;

Status DatapointPoller::every(std::chrono::milliseconds interval,
                              const std::vector<std::string>& names)
{
    // Check all names first, then enter them: an error leaves the
    // schedule unchanged (no half-applied list).
    for (const auto& name : names) {
        const DatapointDescriptor* descriptor = catalog::find(name);
        if (descriptor == nullptr) {
            return fail(validation_error(ErrorCode::UnknownDatapoint,
                                         "unknown datapoint '" + name + "'", name));
        }
        if (!descriptor->readable()) {
            return fail(validation_error(ErrorCode::ReadOnlyDatapoint,
                                         name + " is not readable", name));
        }
    }
    for (const auto& name : names) add(name, interval);
    return ok();
}

// Marks the grid as stale — on the next tick this makes ALL points due
// immediately.
void DatapointPoller::add(std::string name, std::chrono::milliseconds interval)
{
    std::lock_guard lock(impl_->mutex);
    impl_->schedule_cyclic(std::move(name), interval);
    impl_->raster_dirty = true;
}

void DatapointPoller::add_once(std::string name)
{
    std::lock_guard lock(impl_->mutex);
    impl_->schedule_once(std::move(name));
    impl_->raster_dirty = true;
}

// A response still pending then no longer finds the entry and ignores
// it.
void DatapointPoller::remove(const std::string& name)
{
    std::lock_guard lock(impl_->mutex);
    impl_->entries.erase(name);
}

void DatapointPoller::set_class_interval(PollClass poll_class,
                                         std::chrono::milliseconds interval)
{
    std::lock_guard lock(impl_->mutex);
    impl_->class_intervals[poll_class] = interval;
}

void DatapointPoller::set_keepalive(std::chrono::seconds interval)
{
    std::lock_guard lock(impl_->mutex);
    impl_->keepalive = interval;
}

// Overwrites existing entries of the same name (including manually set
// intervals). The lock is released before start() because start() takes
// it itself.
void DatapointPoller::start_defaults()
{
    {
        std::lock_guard lock(impl_->mutex);
        for (const auto& descriptor : catalog::all()) {
            switch (descriptor.poll_class) {
            case PollClass::Disabled:
                break;
            case PollClass::OnConnect:
                impl_->schedule_once(std::string(descriptor.name));
                break;
            default:
                impl_->schedule_cyclic(std::string(descriptor.name),
                                       impl_->class_intervals[descriptor.poll_class]);
                break;
            }
        }
        impl_->raster_dirty = true;
    }
    start();
}

// Sends nothing itself: the next tick() rebuilds the grid and reads
// everything once.
void DatapointPoller::start()
{
    std::lock_guard lock(impl_->mutex);
    impl_->running = true;
    impl_->paused = false;
    impl_->raster_dirty = true;
}

void DatapointPoller::pause()
{
    std::lock_guard lock(impl_->mutex);
    impl_->paused = true;
}

// New grid so the cycles missed during the pause do not count as missed.
// Does NOT start a stopped poller.
void DatapointPoller::resume()
{
    std::lock_guard lock(impl_->mutex);
    impl_->paused = false;
    impl_->raster_dirty = true;
}

// The paused flag is kept (only start() clears it).
void DatapointPoller::stop()
{
    std::lock_guard lock(impl_->mutex);
    impl_->running = false;
}

bool DatapointPoller::running() const noexcept
{
    std::lock_guard lock(impl_->mutex);
    return impl_->active();
}

void DatapointPoller::on_reconnected()
{
    std::lock_guard lock(impl_->mutex);
    impl_->raster_dirty = true;   // once points are read again
}

PollStats DatapointPoller::stats() const
{
    std::lock_guard lock(impl_->mutex);
    return impl_->stats;
}

// With a stale grid this is now (the next tick rebuilds it). The
// keepalive deadline is NOT taken into account here.
DatapointPoller::TimePoint DatapointPoller::next_deadline(TimePoint now) const
{
    std::lock_guard lock(impl_->mutex);
    if (!impl_->active()) return TimePoint::max();
    TimePoint next = TimePoint::max();
    for (const auto& [name, entry] : impl_->entries) {
        (void)name;
        if (entry.once && entry.once_done) continue;
        next = std::min(next, impl_->raster_dirty ? now : entry.next_due);
    }
    return next;
}

void DatapointPoller::tick(TimePoint now, TimePoint last_tx)
{
    std::vector<std::string> due;
    bool need_keepalive = false;

    // Under the lock only collect and advance deadlines; sending happens
    // only after the lock is released.
    {
        std::lock_guard lock(impl_->mutex);
        if (!impl_->active()) return;
        if (impl_->raster_dirty) impl_->reset_raster(now);

        due = impl_->collect_due(now);

        // Fountain keepalive: only if there is nothing to send anyway and
        // the session has been silent for too long (§21.1).
        if (due.empty() && impl_->keepalive.count() > 0 &&
            now - last_tx >= impl_->keepalive) {
            need_keepalive = true;
            impl_->stats.keepalives++;   // under lock: stats() runs in parallel
        }
    }

    if (need_keepalive) {
        send_keepalive();
        return;
    }
    if (!due.empty()) send_poll_requests(due);
}

void DatapointPoller::send_keepalive()
{
    impl_->manager.async_read(
        {"System_Uptime"}, DatapointSource::PeriodicPoll,
        protocol::OperationPriority::Background,
        [](Result<DatapointSnapshot> result) {
            if (!result) {
                log::debug(kLogCat,
                           "keepalive failed: " + result.error().to_string());
            }
        },
        "keepalive");
}

// Coalescing (§13.4). Do not call with mutex held. The response lambda
// holds this — the poller must outlive the response.
void DatapointPoller::send_poll_requests(const std::vector<std::string>& due)
{
    {
        std::lock_guard lock(impl_->mutex);
        impl_->stats.cycles++;
        impl_->stats.requests +=
            (due.size() + kMaxNamesPerRequest - 1) / kMaxNamesPerRequest;
        if (due.size() > 1) impl_->stats.coalesced_points += due.size();
    }

    for (std::size_t offset = 0; offset < due.size();
         offset += kMaxNamesPerRequest) {
        const auto end = std::min(due.size(), offset + kMaxNamesPerRequest);
        std::vector<std::string> chunk(due.begin() + offset, due.begin() + end);

        impl_->manager.async_read(
            chunk, DatapointSource::PeriodicPoll, protocol::OperationPriority::Polling,
            [this, chunk](Result<DatapointSnapshot> result) {
                impl_->on_poll_response(chunk, result);
            });
    }
}

}  // namespace fountainer
