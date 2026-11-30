// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementation of the DatapointManager: read/write, cache, staging,
// subscriptions.
#include "fountainer/datapoints/manager.hpp"

#include <memory>
#include <optional>
#include <utility>

#include "fountainer/datapoints/constraints.hpp"
#include "fountainer/detail/sync_wait.hpp"
#include "fountainer/logging/logger.hpp"

namespace fountainer {

namespace {

constexpr const char* kLogCat = "DATAPOINTS";

// Unknown names are collected, not rejected: newer firmware is NOT an
// error (concept §31.3).
DatapointSnapshot decode_dp_object(const nlohmann::json& dp)
{
    DatapointSnapshot snapshot;
    if (!dp.is_object()) return snapshot;
    for (const auto& [name, raw] : dp.items()) {
        const DatapointDescriptor* descriptor = catalog::find(name);
        if (descriptor == nullptr) {
            snapshot.add_unknown(name);
            continue;
        }
        auto value = value_from_json(*descriptor, raw);
        if (!value) {
            log::warn(kLogCat, "undecodable value for " + name + ": " +
                                   value.error().message);
            snapshot.add_unknown(name);
            continue;
        }
        snapshot.set(name, std::move(*value));
    }
    return snapshot;
}

Status check_read_names(const std::vector<std::string>& names)
{
    if (names.empty()) {
        return fail(validation_error(
            ErrorCode::EmptySelection,
            "read() needs explicit names — an empty dp_read would only return "
            "the volatile datapoints on the local transport"));
    }
    for (const auto& name : names) {
        if (catalog::find(name) == nullptr) {
            return fail(validation_error(ErrorCode::UnknownDatapoint,
                                         "unknown datapoint '" + name + "'",
                                         name));
        }
    }
    return ok();
}

// Budget for the names of ONE dp_read: each name costs its length plus
// quotes and comma; the rest of the 2048 B frame is left for the envelope.
constexpr std::size_t kMaxReadNamesBytes = 1500;

DatapointSnapshot snapshot_from_read_response(const nlohmann::json& response)
{
    auto snapshot = decode_dp_object(response.value("dp", nlohmann::json::object()));
    for (const auto& entry : response.value("unknown", nlohmann::json::array())) {
        if (entry.is_string()) snapshot.add_unknown(entry.get<std::string>());
    }
    return snapshot;
}

}  // namespace

std::string_view to_string(DatapointSource source) noexcept
{
    switch (source) {
    case DatapointSource::ExplicitRead:      return "explicit_read";
    case DatapointSource::PeriodicPoll:      return "periodic_poll";
    case DatapointSource::UnsolicitedReport: return "unsolicited_report";
    case DatapointSource::WriteReadback:     return "write_readback";
    }
    return "?";
}

std::string_view to_string(DataQuality quality) noexcept
{
    switch (quality) {
    case DataQuality::Unknown: return "unknown";
    case DataQuality::Good:    return "good";
    case DataQuality::Stale:   return "stale";
    case DataQuality::Invalid: return "invalid";
    }
    return "?";
}

// Held as a shared_ptr so the subscription tokens can reference it via
// weak_ptr. submit and runner are set once in bind(); everything else is
// protected by mutex.
struct DatapointManager::Impl {
    SubmitFn submit;
    BlockingRunner runner;

    mutable std::mutex mutex;
    // Transparent comparison for lookup by string_view.
    std::map<std::string, CachedValue, std::less<>> cache;
    // Held as a WriteSet: its set() checks name, writability, type.
    DatapointWriteSet staged;

    struct Slot {
        std::uint64_t token;
        std::string name;   // empty = subscribe_all
        std::function<void(const AnyDatapointChange&)> callback;
    };
    std::vector<Slot> subscriptions;
    std::uint64_t next_token = 0;

    // Takes mutex itself and only COLLECTS the due callbacks — they are
    // called outside the lock. Notification happens only on the first value
    // or a value change. The callbacks are COPIED, so a subscriber that
    // unsubscribes concurrently may still be called once more.
    std::vector<std::function<void()>> update_cache(const DatapointSnapshot& snapshot,
                                                    DatapointSource source,
                                                    std::optional<std::uint32_t> seq)
    {
        const auto now = std::chrono::steady_clock::now();
        std::vector<std::function<void()>> notifications;

        std::lock_guard lock(mutex);
        for (const auto& [name, value] : snapshot.values()) {
            const DatapointDescriptor* descriptor = catalog::find(name);
            if (descriptor == nullptr) continue;

            // A freshly created entry (Unknown) always counts as a change.
            auto& entry = cache[name];
            std::optional<DatapointValue> old;
            const bool had_value = entry.quality != DataQuality::Unknown;
            if (had_value) old = entry.value;
            const bool changed = !had_value || entry.value != value;

            entry.value = value;
            entry.received_at = now;
            entry.source = source;
            entry.quality = DataQuality::Good;
            entry.report_sequence = seq;

            if (!changed) continue;

            AnyDatapointChange change;
            change.descriptor = descriptor;
            change.value = value;
            change.old_value = std::move(old);
            change.source = source;
            change.received_at = now;
            queue_callbacks(name, change, notifications);
        }
        return notifications;
    }

    // Caller holds mutex.
    void queue_callbacks(const std::string& name, const AnyDatapointChange& change,
                         std::vector<std::function<void()>>& notifications) const
    {
        for (const auto& slot : subscriptions) {
            if (slot.name.empty() || slot.name == name) {
                notifications.push_back(
                    [callback = slot.callback, change] { callback(change); });
            }
        }
    }

    // Common feed path for read response, readback and report; the
    // subscribers are called WITHOUT the lock.
    void apply(const DatapointSnapshot& snapshot, DatapointSource source,
               std::optional<std::uint32_t> seq)
    {
        for (auto& call : update_cache(snapshot, source, seq)) call();
    }

    // One dp_read request. The response lambda holds this (the Impl): the
    // manager must outlive the response.
    void submit_read(std::vector<std::string> names, DatapointSource source,
                     protocol::OperationPriority priority, ReadCompletion completion,
                     std::string coalesce_key)
    {
        protocol::RequestSpec spec;
        spec.type = "dp_read";
        spec.body = {{"names", names}};
        spec.priority = priority;
        spec.coalesce_key = std::move(coalesce_key);

        submit(std::move(spec),
               [this, source, completion = std::move(completion)](
                   Result<nlohmann::json> response) {
                   if (!response) {
                       completion(fail(response.error()));
                       return;
                   }
                   // Only a JSON object can be evaluated; anything else would
                   // throw on field access (IO thread).
                   if (!response->is_object()) {
                       completion(fail(protocol_error(ErrorCode::MalformedMessage,
                                                      "dp_read response is not an object")));
                       return;
                   }
                   auto snapshot = snapshot_from_read_response(*response);
                   // Cache and subscribers first, then the caller - so the
                   // completion already sees the updated cache.
                   apply(snapshot, source, std::nullopt);
                   completion(std::move(snapshot));
               });
    }

    DatapointWriteSet staged_copy() const
    {
        std::lock_guard lock(mutex);
        return staged;
    }
};

DatapointManager::DatapointManager() : impl_(std::make_shared<Impl>()) {}
// Defined here because Impl is only complete in this file.
DatapointManager::~DatapointManager() = default;

// No lock — once by the client, before any requests run.
void DatapointManager::bind(SubmitFn submit, BlockingRunner runner)
{
    impl_->submit = std::move(submit);
    impl_->runner = std::move(runner);
}

// --- Async core ---

std::vector<std::vector<std::string>> DatapointManager::split_for_frames(
std::vector<std::string> names)
{
    std::vector<std::vector<std::string>> chunks(1);
    std::size_t used = 0;
    for (auto& name : names) {
        const std::size_t cost = name.size() + 3;
        if (!chunks.back().empty() && used + cost > kMaxReadNamesBytes) {
            chunks.emplace_back();
            used = 0;
        }
        used += cost;
        chunks.back().push_back(std::move(name));
    }
    return chunks;
}

// A dp_read frame must fit the firmware's local receive buffer
// (LOCAL_MAX_FRAME_SIZE = 2048 B, envelope included); a longer name list
// is split into several requests and the answers are merged.
void DatapointManager::async_read(std::vector<std::string> names,
                                  DatapointSource source,
                                  protocol::OperationPriority priority,
                                  ReadCompletion completion,
                                  std::string coalesce_key)
{
    if (auto status = check_read_names(names); !status) {
        completion(fail(status.error()));
        return;
    }

    auto chunks = split_for_frames(std::move(names));
    if (chunks.size() == 1) {
        impl_->submit_read(std::move(chunks.front()), source, priority,
                    std::move(completion), std::move(coalesce_key));
        return;
    }

    // All parts answer on the IO thread, one after the other: no lock needed.
    struct Merge {
        DatapointSnapshot snapshot;
        std::optional<Error> error;
        std::size_t pending;
        ReadCompletion completion;
    };
    auto merge = std::make_shared<Merge>();
    merge->pending = chunks.size();
    merge->completion = std::move(completion);

    for (std::size_t i = 0; i < chunks.size(); i++) {
        auto key = coalesce_key.empty() ? std::string{}
                                        : coalesce_key + "#" + std::to_string(i);
        impl_->submit_read(std::move(chunks[i]), source, priority,
                    [merge](Result<DatapointSnapshot> part) {
                        if (part) {
                            for (const auto& [name, value] : part->values()) {
                                merge->snapshot.set(name, value);
                            }
                            for (const auto& name : part->unknown()) {
                                merge->snapshot.add_unknown(name);
                            }
                        } else if (!merge->error) {
                            merge->error = part.error();
                        }
                        if (--merge->pending > 0) return;
                        if (merge->error) {
                            merge->completion(fail(*merge->error));
                        } else {
                            merge->completion(std::move(merge->snapshot));
                        }
                    },
                    std::move(key));
    }
}

// The coalesce key "read_all" lets the dispatcher merge full reads that
// are waiting at the same time.
void DatapointManager::async_read_all(ReadCompletion completion)
{
    // Concept §12: ALWAYS all kDatapointCount names — names=[] returned only
    // the VOLATILE points locally.
    std::vector<std::string> names;
    names.reserve(kDatapointCount);
    for (const auto& descriptor : catalog::all()) {
        names.emplace_back(descriptor.name);
    }
    async_read(std::move(names), DatapointSource::ExplicitRead,
               protocol::OperationPriority::InteractiveRead, std::move(completion),
               "read_all");
}

// catalog::find() cannot return nullptr here: the WriteSet only accepts
// catalog names.
void DatapointManager::async_write(const DatapointWriteSet& changes,
                                   WriteCompletion completion)
{
    if (auto status = changes.validate(); !status) {
        completion(fail(status.error()));
        return;
    }
    nlohmann::json dp = nlohmann::json::object();
    for (const auto& [name, value] : changes.values()) {
        dp[name] = value_to_json(*catalog::find(name), value);
    }

    // A rejection by the device is NOT an error but a WriteResult with
    // status/errors.
    protocol::RequestSpec spec;
    spec.type = "dp_write";
    spec.body = {{"dp", std::move(dp)}};
    spec.priority = protocol::OperationPriority::InteractiveControl;

    impl_->submit(std::move(spec),
                  [this, completion = std::move(completion)](
                      Result<nlohmann::json> response) {
                      if (!response) {
                          completion(fail(response.error()));
                          return;
                      }
                      WriteResult result;
                      try {
                          result = parse_write_result(*response);
                      } catch (const nlohmann::json::exception& e) {
                          completion(fail(protocol_error(
                              ErrorCode::MalformedMessage,
                              std::string("malformed dp_write_result: ") + e.what())));
                          return;
                      }
                      completion(std::move(result));
                  });
}

// Throws on wrongly typed fields (the caller catches that).
WriteResult DatapointManager::parse_write_result(const nlohmann::json& message)
{
    WriteResult result;
    result.status = message.value("status", std::string{});
    // Errors per datapoint: {"Name": "reason"}; non-strings as JSON text.
    if (const auto it = message.find("errors"); it != message.end() && it->is_object()) {
        for (const auto& [name, reason] : it->items()) {
            result.errors.push_back(
                WriteError{name, reason.is_string() ? reason.get<std::string>()
                                                    : reason.dump()});
        }
    }
    // Also pick up single errors ("error":"unknown_command" style).
    if (const auto it = message.find("error"); it != message.end() && it->is_string()) {
        result.errors.push_back(WriteError{"", it->get<std::string>()});
    }
    if (const auto it = message.find("warning"); it != message.end() && it->is_string()) {
        result.warning = it->get<std::string>();
    }
    if (const auto it = message.find("network_save");
        it != message.end() && it->is_number()) {
        result.network_save = static_cast<std::uint8_t>(it->get<int>());
    }

    // Make use of the readback (concept §11.4): no extra dp_read needed.
    if (const auto it = message.find("readback"); it != message.end() && it->is_object()) {
        result.readback = decode_dp_object(*it);
        impl_->apply(result.readback, DatapointSource::WriteReadback, std::nullopt);
    }
    return result;
}

// --- Synchronous wrappers ---

Result<DatapointSnapshot> DatapointManager::read_names(std::vector<std::string> names)
{
    return detail::sync_wait<DatapointSnapshot>(
        impl_->runner,
        [this, names = std::move(names)](
            std::function<void(Result<DatapointSnapshot>)> done) mutable {
            async_read(std::move(names), DatapointSource::ExplicitRead,
                       protocol::OperationPriority::InteractiveRead,
                       std::move(done));
        });
}

Result<DatapointSnapshot> DatapointManager::read_all()
{
    return detail::sync_wait<DatapointSnapshot>(
        impl_->runner,
        [this](std::function<void(Result<DatapointSnapshot>)> done) {
            async_read_all(std::move(done));
        });
}

// If the name is missing from the snapshot (device does not know it or the
// value was not decodable), the result is UnknownDatapoint.
Result<DatapointValue> DatapointManager::read(std::string_view name)
{
    auto snapshot = read_names({std::string(name)});
    if (!snapshot) return fail(snapshot.error());
    const DatapointValue* value = snapshot->find(name);
    if (value == nullptr) {
        return fail(validation_error(ErrorCode::UnknownDatapoint,
                                     "device did not return '" + std::string(name) +
                                         "'",
                                     std::string(name)));
    }
    return *value;
}

// changes may go into the lambda by reference: async_write reads the set
// completely while the caller is still blocking here.
Result<WriteResult> DatapointManager::write(const DatapointWriteSet& changes)
{
    return detail::sync_wait<WriteResult>(
        impl_->runner,
        [this, &changes](std::function<void(Result<WriteResult>)> done) {
            async_write(changes, std::move(done));
        });
}

Result<WriteResult> DatapointManager::write(std::string_view name, DatapointValue value)
{
    DatapointWriteSet changes;
    if (auto status = changes.set(name, std::move(value)); !status) {
        return fail(status.error());
    }
    return write(changes);
}

// --- Cache ---

// Stale entries are returned, the caller judges quality itself.
std::optional<CachedValue> DatapointManager::cached_raw(std::string_view name) const
{
    std::lock_guard lock(impl_->mutex);
    const auto it = impl_->cache.find(name);
    if (it == impl_->cache.end() || it->second.quality == DataQuality::Unknown) {
        return std::nullopt;
    }
    return it->second;
}

DatapointSnapshot DatapointManager::cached_snapshot() const
{
    DatapointSnapshot snapshot;
    std::lock_guard lock(impl_->mutex);
    for (const auto& [name, entry] : impl_->cache) {
        if (entry.quality != DataQuality::Unknown) snapshot.set(name, entry.value);
    }
    return snapshot;
}

// --- Staging/commit ---

// Only name, writability and wire type are checked here; value range and
// cross-field rules are checked only by validate_staged().
Status DatapointManager::stage(std::string_view name, DatapointValue value)
{
    std::lock_guard lock(impl_->mutex);
    return impl_->staged.set(name, std::move(value));
}

bool DatapointManager::has_staged_changes() const
{
    std::lock_guard lock(impl_->mutex);
    return !impl_->staged.empty();
}

// Works on a copy of the staging (no lock during the check): first each
// value individually, then the cross-field rules.
Status DatapointManager::validate_staged() const
{
    const DatapointWriteSet changes = impl_->staged_copy();
    // Empty staging is no error here (validate() would report EmptySelection).
    if (!changes.empty()) {
        if (auto status = changes.validate(); !status) return status;
    }
    return validate_constraints(changes);
}

// WriteSet values take precedence, the cache supplies missing operands.
Status DatapointManager::validate_constraints(const DatapointWriteSet& changes) const
{
    return check_cross_constraints(
        changes, [this](std::string_view name) -> std::optional<double> {
            const auto cached = cached_raw(name);
            return cached ? numeric_of(cached->value) : std::nullopt;
        });
}

Result<WriteResult> DatapointManager::commit()
{
    // The write works on a copy without the lock (write() blocks on the
    // network).
    const DatapointWriteSet changes = impl_->staged_copy();
    if (changes.empty()) {
        return fail(validation_error(ErrorCode::EmptySelection,
                                     "no staged changes to commit"));
    }
    auto result = write(changes);
    if (result && result->applied()) {
        // Discard only after device confirmation — on "rejected" the
        // staging is kept for a correction by the application.
        discard_staged();
    }
    return result;
}

void DatapointManager::discard_staged()
{
    std::lock_guard lock(impl_->mutex);
    impl_->staged.clear();
}

// --- Subscriptions ---

// The name is not checked against the catalog. Since callbacks are
// delivered without the lock, subscribing/unsubscribing from within a
// callback is allowed too.
Subscription DatapointManager::subscribe_raw(
    std::string_view name, std::function<void(const AnyDatapointChange&)> callback)
{
    std::lock_guard lock(impl_->mutex);
    const std::uint64_t token = ++impl_->next_token;
    impl_->subscriptions.push_back(
        Impl::Slot{token, std::string(name), std::move(callback)});
    // weak: the token may outlive the manager (unsubscribe becomes a no-op).
    return Subscription([weak = std::weak_ptr<Impl>(impl_), token] {
        auto impl = weak.lock();
        if (!impl) return;
        std::lock_guard inner(impl->mutex);
        std::erase_if(impl->subscriptions,
                      [token](const Impl::Slot& slot) { return slot.token == token; });
    });
}

Subscription DatapointManager::subscribe_all(
    std::function<void(const AnyDatapointChange&)> callback)
{
    return subscribe_raw({}, std::move(callback));
}

// --- Feed ---

DatapointSnapshot DatapointManager::ingest_report(const nlohmann::json& dp,
                                                  DatapointSource source,
                                                  std::optional<std::uint32_t> sequence)
{
    auto snapshot = decode_dp_object(dp);
    impl_->apply(snapshot, source, sequence);
    return snapshot;
}

// Subscribers are NOT notified here (no value change).
void DatapointManager::mark_all_stale()
{
    std::lock_guard lock(impl_->mutex);
    for (auto& [name, entry] : impl_->cache) {
        (void)name;
        if (entry.quality == DataQuality::Good) entry.quality = DataQuality::Stale;
    }
}

}  // namespace fountainer
