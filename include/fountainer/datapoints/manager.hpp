// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// DatapointManager (Konzept §11): Katalogzugriff, Read/Write, Cache,
// Readback-Verarbeitung, Push-Reports, Staging/Commit, Subscriptions.
// Er besitzt KEINE Timerlogik — zyklisches Polling macht DatapointPoller.
//
// Begriffsdisziplin (Konzept §11.5):
//   read()    Netzwerk           cached()   nur lokaler Cache
//   stage()   lokale Absicht     commit()   staged Werte atomar schreiben
//
// Threading: Die async_*-Methoden und ingest_* laufen auf dem IO-Thread des
// Clients. Die synchronen Methoden blockieren und duerfen deshalb NICHT aus
// Callbacks (IO-Thread) gerufen werden — der Client erkennt das und liefert
// dann InvalidState statt Deadlock.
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
#include <fountainer/events.hpp>
#include <fountainer/protocol/dispatcher.hpp>

namespace fountainer {

// Cache-/Wertaenderung fuer Subscriptions (Konzept §14).
struct AnyDatapointChange {
    const DatapointDescriptor* descriptor = nullptr;
    DatapointValue value{};
    std::optional<DatapointValue> old_value;
    DatapointSource source = DatapointSource::ExplicitRead;
    std::chrono::steady_clock::time_point received_at{};
};

template <typename T>
struct DatapointChange {
    T value;
    std::optional<T> old_value;
    DatapointSource source;
    std::chrono::steady_clock::time_point received_at;
};

class DatapointManager {
public:
    // Bruecke zur Session: Request absetzen (laeuft auf dem IO-Thread).
    using SubmitFn =
        std::function<void(protocol::RequestSpec, protocol::ResponseHandler)>;
    // Synchrone Wrapper: uebergibt die Arbeit an den IO-Thread; liefert einen
    // Fehler, wenn vom IO-Thread selbst gerufen (Deadlock-Schutz im Client).
    using BlockingRunner = std::function<Status(std::function<void()>)>;

    using ReadCompletion = std::function<void(Result<DatapointSnapshot>)>;
    using WriteCompletion = std::function<void(Result<WriteResult>)>;

    DatapointManager();
    ~DatapointManager();
    DatapointManager(const DatapointManager&) = delete;
    DatapointManager& operator=(const DatapointManager&) = delete;

    // Verdrahtung durch den Client.
    void bind(SubmitFn submit, BlockingRunner runner);

    // ------------------------------------------------------------------
    // Asynchrone Kern-API (IO-Thread-sicher)
    // ------------------------------------------------------------------

    // Explizite Namensliste; leere Liste ist ein Fehler (die Firmware wuerde
    // lokal nur die VOLATILE-Punkte liefern — Konzept §12).
    void async_read(std::vector<std::string> names, DatapointSource source,
                    protocol::OperationPriority priority, ReadCompletion completion,
                    std::string coalesce_key = {});

    void async_read_all(ReadCompletion completion);

    void async_write(const DatapointWriteSet& changes, WriteCompletion completion);

    // ------------------------------------------------------------------
    // Synchrone Convenience-API (nicht vom IO-Thread!)
    // ------------------------------------------------------------------

    template <ReadableDatapoint DP>
    Result<typename DP::value_type> read(const DP& datapoint)
    {
        auto snapshot = read_names({std::string(datapoint.name)});
        if (!snapshot) return fail(snapshot.error());
        return snapshot->get(datapoint);
    }

    // Mehrere Datenpunkte in EINEM Request.
    template <ReadableDatapoint... DP>
        requires(sizeof...(DP) > 1)
    Result<DatapointSnapshot> read(const DP&... datapoints)
    {
        return read_names({std::string(datapoints.name)...});
    }

    Result<DatapointSnapshot> read_names(std::vector<std::string> names);
    Result<DatapointSnapshot> read_all();

    // Dynamische Laufzeit-API (Konzept §10.5) — zweiter Layer, nicht Default.
    Result<DatapointValue> read(std::string_view name);

    template <WritableDatapoint DP>
    Result<WriteResult> write(const DP& datapoint, typename DP::value_type value)
    {
        DatapointWriteSet changes;
        changes.set(datapoint, std::move(value));
        return write(changes);
    }

    Result<WriteResult> write(const DatapointWriteSet& changes);
    Result<WriteResult> write(std::string_view name, DatapointValue value);

    // ------------------------------------------------------------------
    // Cache (rein lokal, nie Netzwerk)
    // ------------------------------------------------------------------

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
    [[nodiscard]] DatapointSnapshot cached_snapshot() const;

    // ------------------------------------------------------------------
    // Staging/Commit fuer Konfigurationseditoren (Konzept §11.6)
    // ------------------------------------------------------------------

    template <WritableDatapoint DP>
    Status stage(const DP& datapoint, typename DP::value_type value)
    {
        return stage(datapoint.name, *make_value(catalog::at(datapoint),
                                                 std::move(value)));
    }

    Status stage(std::string_view name, DatapointValue value);
    [[nodiscard]] bool has_staged_changes() const;

    // Prueft Einzelwert- UND Cross-Field-Constraints (Spiegel von
    // dp_constraints_ok() der Firmware); fehlende Operanden kommen aus dem
    // Cache. Vorvalidierung — autoritativ bleibt die Firmware (§11.7).
    [[nodiscard]] Status validate_staged() const;
    [[nodiscard]] Status validate_constraints(const DatapointWriteSet& changes) const;
    Result<WriteResult> commit();
    void discard_staged();

    // ------------------------------------------------------------------
    // Subscriptions (Konzept §14) — Cacheaenderungen, Zustellung ausserhalb
    // jedes internen Locks.
    // ------------------------------------------------------------------

    template <ReadableDatapoint DP, typename Callback>
    Subscription subscribe(const DP& datapoint, Callback&& callback)
    {
        return subscribe_raw(
            datapoint.name,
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

    Subscription subscribe_raw(std::string_view name,
                               std::function<void(const AnyDatapointChange&)> cb);
    Subscription subscribe_all(std::function<void(const AnyDatapointChange&)> cb);

    // ------------------------------------------------------------------
    // Einspeisung durch Client/Session (IO-Thread)
    // ------------------------------------------------------------------

    // dp-Objekt eines dp_report in den Cache uebernehmen.
    DatapointSnapshot ingest_report(const nlohmann::json& dp, DatapointSource source,
                                    std::optional<std::uint32_t> sequence);

    // Verbindung weg: Werte behalten, aber als Stale markieren (§21.3).
    void mark_all_stale();

private:
    Result<WriteResult> write_json(nlohmann::json dp_object,
                                   protocol::OperationPriority priority);
    void async_write_json(nlohmann::json dp_object,
                          protocol::OperationPriority priority,
                          WriteCompletion completion);
    WriteResult parse_write_result(const nlohmann::json& message);

    struct Impl;
    // shared + weak in den Subscription-Tokens (wie EventBus): Tokens
    // duerfen den Manager gefahrlos ueberleben.
    std::shared_ptr<Impl> impl_;
};

}  // namespace fountainer
