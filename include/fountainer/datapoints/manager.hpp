// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// DatapointManager (concept §11): read/write, cache, staging/commit,
// subscriptions; cyclic polling is done by DatapointPoller. read() = network,
// cached() = cache only, stage() = local intent, commit() = atomic write.
// Threading: async_*/ingest_* run on the IO thread; the synchronous methods
// block and return InvalidState when called from the IO thread.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <fountainer/datapoints/catalog.hpp>
#include <fountainer/datapoints/snapshot.hpp>
#include <fountainer/datapoints/write_set.hpp>
#include <fountainer/detail/service_binding.hpp>
#include <fountainer/events.hpp>
#include <fountainer/protocol/dispatcher.hpp>

namespace fountainer {

struct AnyDatapointChange {
    const DatapointDescriptor* descriptor = nullptr;
    DatapointValue value{};
    std::optional<DatapointValue> old_value;
    DatapointSource source = DatapointSource::ExplicitRead;
    std::chrono::steady_clock::time_point received_at{};
};

// old_value is absent for a datapoint's first value.
template <typename T>
struct DatapointChange {
    T value;
    std::optional<T> old_value;
    DatapointSource source;
    std::chrono::steady_clock::time_point received_at;
};

// Cache, staging and subscriptions are mutex-protected (any thread).
class DatapointManager {
public:
    using SubmitFn = detail::SubmitFn;
    using BlockingRunner = detail::BlockingRunner;

    // Result callbacks of the async_ methods; exactly one call — on the IO
    // thread, or directly in the caller for input errors detected locally.
    using ReadCompletion = std::function<void(Result<DatapointSnapshot>)>;
    using WriteCompletion = std::function<void(Result<WriteResult>)>;

    // Until bind() the synchronous methods return Internal; the async_
    // methods must not be called.
    DatapointManager();
    ~DatapointManager();
    DatapointManager(const DatapointManager&) = delete;
    DatapointManager& operator=(const DatapointManager&) = delete;

    void bind(SubmitFn submit, BlockingRunner runner);

    // --- Asynchronous core API (IO-thread-safe) ---

    // An empty list is an error (the firmware would locally return only the
    // VOLATILE points, §12). Without network: EmptySelection, UnknownDatapoint.
    // Values are cached and reported to subscriptions before completion runs.
    // A name list too long for one frame is sent as several requests; the
    // completion gets the merged snapshot or the first error.
    // Splits a name list into parts that each fit one dp_read frame of the
    // device (2048 B including the envelope); order is preserved.
    [[nodiscard]] static std::vector<std::vector<std::string>> split_for_frames(
        std::vector<std::string> names);

    void async_read(std::vector<std::string> names, DatapointSource source,
                    protocol::OperationPriority priority, ReadCompletion completion,
                    std::string coalesce_key = {});

    // All names, split into as few dp_read requests as the device's frame
    // limit allows; pending read_all calls are coalesced.
    void async_read_all(ReadCompletion completion);

    // Atomic dp_write. A changes.validate() error comes back without network;
    // a rejection by the device is a WriteResult with applied() == false.
    void async_write(const DatapointWriteSet& changes, WriteCompletion completion);

    // --- Synchronous convenience API (not from the IO thread!) ---

    // Errors: transport/timeout, UnknownDatapoint (device did not return it),
    // TypeMismatch.
    template <ReadableDatapoint DP>
    Result<typename DP::value_type> read(const DP& datapoint)
    {
        auto snapshot = read_names({std::string(datapoint.name)});
        if (!snapshot) return fail(snapshot.error());
        return snapshot->get(datapoint);
    }

    // Several datapoints in ONE request.
    template <ReadableDatapoint... DP>
        requires(sizeof...(DP) > 1)
    Result<DatapointSnapshot> read(const DP&... datapoints)
    {
        return read_names({std::string(datapoints.name)...});
    }

    // Names the device did not return are missing from the snapshot.
    Result<DatapointSnapshot> read_names(std::vector<std::string> names);
    Result<DatapointSnapshot> read_all();

    // Dynamic, by wire name (concept §10.5); UnknownDatapoint if the name is
    // not in the catalog or the device does not return it.
    Result<DatapointValue> read(std::string_view name);

    template <WritableDatapoint DP>
    Result<WriteResult> write(const DP& datapoint, typename DP::value_type value)
    {
        DatapointWriteSet changes;
        changes.set(datapoint, std::move(value));
        return write(changes);
    }

    Result<WriteResult> write(const DatapointWriteSet& changes);
    // Dynamic: UnknownDatapoint, ReadOnlyDatapoint, TypeMismatch without network.
    Result<WriteResult> write(std::string_view name, DatapointValue value);

    // --- Cache (purely local, never network) ---

    // nullopt if never received. Mind quality: after a connection loss
    // values are Stale.
    template <ReadableDatapoint DP>
    [[nodiscard]] std::optional<CachedDatapoint<typename DP::value_type>> cached(
        const DP& datapoint) const
    {
        const auto raw = cached_raw(datapoint.name);
        if (!raw) return std::nullopt;
        const auto* typed = std::get_if<typename DP::value_type>(&raw->value);
        if (typed == nullptr) return std::nullopt;
        return CachedDatapoint<typename DP::value_type>{
            *typed, raw->received_at, raw->source, raw->quality,
            raw->report_sequence};
    }

    [[nodiscard]] std::optional<CachedValue> cached_raw(std::string_view name) const;
    // Includes Stale values, without metadata.
    [[nodiscard]] DatapointSnapshot cached_snapshot() const;

    // --- Staging/commit for configuration editors (concept §11.6) ---

    // No network; value ranges are only checked by validate_staged()/commit().
    template <WritableDatapoint DP>
    Status stage(const DP& datapoint, typename DP::value_type value)
    {
        return stage(datapoint.name, *make_value(catalog::at(datapoint),
                                                 std::move(value)));
    }

    // Errors: UnknownDatapoint, ReadOnlyDatapoint, TypeMismatch.
    Status stage(std::string_view name, DatapointValue value);
    [[nodiscard]] bool has_staged_changes() const;

    // Single-value AND cross-field constraints; missing operands come from
    // the cache. Pre-validation only (§11.7).
    [[nodiscard]] Status validate_staged() const;
    // Only the cross-field rules (the rest from the cache).
    [[nodiscard]] Status validate_constraints(const DatapointWriteSet& changes) const;
    // ONE atomic dp_write (synchronous, not from the IO thread). Nothing staged
    // -> EmptySelection. Staging is only cleared after "applied". Checks single
    // values only; check cross-field rules beforehand with validate_staged().
    Result<WriteResult> commit();
    void discard_staged();

    // --- Subscriptions (concept §14), delivery without an internal lock ---

    // Reports every VALUE CHANGE in the cache (including the first value),
    // whatever the source. The callback runs on the ingesting thread (client:
    // IO thread).
    template <ReadableDatapoint DP, typename Callback>
    Subscription subscribe(const DP& datapoint, Callback&& callback)
    {
        return subscribe_raw(
            datapoint.name,
            // Values of a mismatched type are not delivered.
            [cb = std::forward<Callback>(callback)](const AnyDatapointChange& change) {
                using T = typename DP::value_type;
                if (const T* typed = std::get_if<T>(&change.value)) {
                    std::optional<T> old;
                    if (change.old_value) {
                        if (const T* prev = std::get_if<T>(&*change.old_value)) {
                            old = *prev;
                        }
                    }
                    cb(DatapointChange<T>{*typed, std::move(old), change.source,
                                          change.received_at});
                }
            });
    }

    // The name is not checked against the catalog; empty = all datapoints.
    Subscription subscribe_raw(std::string_view name,
                               std::function<void(const AnyDatapointChange&)> cb);
    Subscription subscribe_all(std::function<void(const AnyDatapointChange&)> cb);

    // --- Ingestion by client/session (IO thread) ---

    // Takes the dp object of a dp_report into the cache and reports changes
    // to the subscriptions; unknown names end up under unknown().
    DatapointSnapshot ingest_report(const nlohmann::json& dp, DatapointSource source,
                                    std::optional<std::uint32_t> sequence);

    // Connection lost: keep values but mark them Stale (§21.3).
    void mark_all_stale();

private:
    WriteResult parse_write_result(const nlohmann::json& message);

    struct Impl;
    // shared + weak in the tokens: they may outlive the manager.
    std::shared_ptr<Impl> impl_;
};

}  // namespace fountainer
