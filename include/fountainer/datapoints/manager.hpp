// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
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
#include <fountainer/detail/service_binding.hpp>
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

// Typisierte Form von AnyDatapointChange fuer subscribe(). old_value fehlt
// beim ersten Wert eines Datenpunkts.
template <typename T>
struct DatapointChange {
    T value;
    std::optional<T> old_value;
    DatapointSource source;
    std::chrono::steady_clock::time_point received_at;
};

// Zentrale Datenpunkt-API des Clients. Cache, Staging und Subscriptions
// sind durch einen internen Mutex geschuetzt und von jedem Thread nutzbar.
class DatapointManager {
public:
    // Bruecke zur Session bzw. zum IO-Thread (siehe service_binding.hpp).
    using SubmitFn = detail::SubmitFn;
    using BlockingRunner = detail::BlockingRunner;

    // Ergebnis-Callbacks der async_-Methoden; genau ein Aufruf — auf dem
    // IO-Thread, bei lokal erkannten Eingabefehlern direkt im Aufrufer.
    using ReadCompletion = std::function<void(Result<DatapointSnapshot>)>;
    using WriteCompletion = std::function<void(Result<WriteResult>)>;

    // Leerer Cache, noch ungebunden: bis bind() liefern die synchronen
    // Methoden Internal, die async_-Methoden duerfen nicht gerufen werden.
    DatapointManager();
    ~DatapointManager();
    DatapointManager(const DatapointManager&) = delete;
    DatapointManager& operator=(const DatapointManager&) = delete;

    // Verdrahtung durch den Client: submit reicht Requests an die Session,
    // runner traegt die synchronen Wrapper. Einmalig vor dem ersten Request.
    void bind(SubmitFn submit, BlockingRunner runner);

    // ------------------------------------------------------------------
    // Asynchrone Kern-API (IO-Thread-sicher)
    // ------------------------------------------------------------------

    // Explizite Namensliste; leere Liste ist ein Fehler (die Firmware wuerde
    // lokal nur die VOLATILE-Punkte liefern — Konzept §12).
    // Fehler ohne Netzwerk: EmptySelection, UnknownDatapoint. Bei Erfolg
    // sind die Werte bereits im Cache (mit source) und geaenderte Werte an
    // die Subscriptions gemeldet, bevor completion laeuft.
    void async_read(std::vector<std::string> names, DatapointSource source,
                    protocol::OperationPriority priority, ReadCompletion completion,
                    std::string coalesce_key = {});

    // Liest den gesamten Katalog in EINEM dp_read mit allen Namen
    // (Prioritaet InteractiveRead; wartende read_all werden zusammengelegt).
    void async_read_all(ReadCompletion completion);

    // Atomarer dp_write aller Werte (Prioritaet InteractiveControl). Vorab
    // changes.validate(); dessen Fehler kommt ohne Netzwerk. Eine Ablehnung
    // durch das Geraet ist ein WriteResult mit applied() == false. Der
    // Readback landet im Cache. changes wird nur waehrend des Aufrufs gelesen.
    void async_write(const DatapointWriteSet& changes, WriteCompletion completion);

    // ------------------------------------------------------------------
    // Synchrone Convenience-API (nicht vom IO-Thread!)
    // ------------------------------------------------------------------

    // Liest einen Datenpunkt vom Geraet und liefert ihn typisiert. Fehler:
    // Transport/Timeout, UnknownDatapoint (Geraet lieferte ihn nicht),
    // TypeMismatch.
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

    // Synchrones async_read() mit Quelle ExplicitRead, Prioritaet
    // InteractiveRead. Vom Geraet nicht gelieferte Namen fehlen im Snapshot.
    Result<DatapointSnapshot> read_names(std::vector<std::string> names);
    // Synchrones async_read_all(): kompletter Katalog in einem Request.
    Result<DatapointSnapshot> read_all();

    // Dynamische Laufzeit-API (Konzept §10.5) — zweiter Layer, nicht Default.
    // Liest einen Punkt per Wire-Name; UnknownDatapoint, wenn der Name nicht
    // im Katalog steht oder das Geraet ihn nicht liefert.
    Result<DatapointValue> read(std::string_view name);

    // Schreibt einen einzelnen Datenpunkt (dp_write mit einem Eintrag).
    template <WritableDatapoint DP>
    Result<WriteResult> write(const DP& datapoint, typename DP::value_type value)
    {
        DatapointWriteSet changes;
        changes.set(datapoint, std::move(value));
        return write(changes);
    }

    // Synchrones async_write(): mehrere Punkte atomar.
    Result<WriteResult> write(const DatapointWriteSet& changes);
    // Dynamisch per Wire-Name; prueft vorab Name, Schreibbarkeit und Typ
    // (UnknownDatapoint, ReadOnlyDatapoint, TypeMismatch).
    Result<WriteResult> write(std::string_view name, DatapointValue value);

    // ------------------------------------------------------------------
    // Cache (rein lokal, nie Netzwerk)
    // ------------------------------------------------------------------

    // Letzter bekannter Wert, typisiert. nullopt, wenn noch nie empfangen
    // (oder der Cachewert einen anderen Typ traegt). quality beachten: nach
    // einem Verbindungsverlust sind Werte Stale.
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

    // Dynamische Variante per Wire-Name; nullopt, wenn noch nie empfangen.
    [[nodiscard]] std::optional<CachedValue> cached_raw(std::string_view name) const;
    // Kopie aller bisher empfangenen Werte (auch Stale), ohne Metadaten.
    [[nodiscard]] DatapointSnapshot cached_snapshot() const;

    // ------------------------------------------------------------------
    // Staging/Commit fuer Konfigurationseditoren (Konzept §11.6)
    // ------------------------------------------------------------------

    // Merkt eine geplante Aenderung lokal vor (kein Netzwerk); ein erneutes
    // stage() desselben Punkts ersetzt den Wert. Wertebereiche prueft erst
    // validate_staged() bzw. commit().
    template <WritableDatapoint DP>
    Status stage(const DP& datapoint, typename DP::value_type value)
    {
        return stage(datapoint.name, *make_value(catalog::at(datapoint),
                                                 std::move(value)));
    }

    // Dynamisch per Wire-Name. Fehler: UnknownDatapoint, ReadOnlyDatapoint,
    // TypeMismatch.
    Status stage(std::string_view name, DatapointValue value);
    // true, solange vorgemerkte Aenderungen auf commit()/discard warten.
    [[nodiscard]] bool has_staged_changes() const;

    // Prueft Einzelwert- UND Cross-Field-Constraints (Spiegel von
    // dp_constraints_ok() der Firmware); fehlende Operanden kommen aus dem
    // Cache. Vorvalidierung — autoritativ bleibt die Firmware (§11.7).
    [[nodiscard]] Status validate_staged() const;
    // Nur die Cross-Field-Regeln fuer ein WriteSet (Rest aus dem Cache);
    // Einzelwertgrenzen prueft DatapointWriteSet::validate().
    [[nodiscard]] Status validate_constraints(const DatapointWriteSet& changes) const;
    // Schreibt alle vorgemerkten Werte als EINEN atomaren dp_write
    // (synchron, nicht vom IO-Thread). Nichts vorgemerkt -> EmptySelection.
    // Das Staging wird nur nach "applied" geleert; bei Ablehnung oder
    // Fehler bleibt es stehen. Geprueft werden hier nur die Einzelwerte;
    // die Cross-Field-Regeln vorab mit validate_staged() pruefen.
    Result<WriteResult> commit();
    // Verwirft alle vorgemerkten Aenderungen ohne Netzwerkzugriff.
    void discard_staged();

    // ------------------------------------------------------------------
    // Subscriptions (Konzept §14) — Cacheaenderungen, Zustellung ausserhalb
    // jedes internen Locks.
    // ------------------------------------------------------------------

    // Ruft callback(DatapointChange<T>) bei jeder WERTAENDERUNG des
    // Datenpunkts im Cache (auch beim ersten Wert), egal aus welcher Quelle;
    // ein erneut empfangener gleicher Wert meldet nichts. Der Callback
    // laeuft auf dem Thread, der den Wert einspeist (Client: IO-Thread).
    template <ReadableDatapoint DP, typename Callback>
    Subscription subscribe(const DP& datapoint, Callback&& callback)
    {
        return subscribe_raw(
            datapoint.name,
            // Adapter: dynamische Aenderung -> typisierter Callback; Werte
            // mit unpassendem Typ werden nicht zugestellt.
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

    // Dynamische Variante per Wire-Name. Der Name wird nicht gegen den
    // Katalog geprueft; ein leerer Name abonniert alle Datenpunkte.
    Subscription subscribe_raw(std::string_view name,
                               std::function<void(const AnyDatapointChange&)> cb);
    // Aenderungen ALLER Datenpunkte (z. B. fuer Logger/GUI-Tabellen).
    Subscription subscribe_all(std::function<void(const AnyDatapointChange&)> cb);

    // ------------------------------------------------------------------
    // Einspeisung durch Client/Session (IO-Thread)
    // ------------------------------------------------------------------

    // dp-Objekt eines dp_report in den Cache uebernehmen.
    // Liefert die dekodierten Werte (unbekannte Namen unter unknown()) und
    // benachrichtigt Subscriptions ueber geaenderte Werte.
    DatapointSnapshot ingest_report(const nlohmann::json& dp, DatapointSource source,
                                    std::optional<std::uint32_t> sequence);

    // Verbindung weg: Werte behalten, aber als Stale markieren (§21.3).
    void mark_all_stale();

private:
    // dp_write_result -> WriteResult; uebernimmt den Readback in den Cache.
    WriteResult parse_write_result(const nlohmann::json& message);

    struct Impl;
    // shared + weak in den Subscription-Tokens (wie EventBus): Tokens
    // duerfen den Manager gefahrlos ueberleben.
    std::shared_ptr<Impl> impl_;
};

}  // namespace fountainer
