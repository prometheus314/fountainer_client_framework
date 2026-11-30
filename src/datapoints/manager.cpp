// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementierung des DatapointManagers: Read/Write, Cache, Staging,
// Subscriptions.
#include "fountainer/datapoints/manager.hpp"

#include <utility>

#include "fountainer/datapoints/constraints.hpp"
#include "fountainer/detail/sync_wait.hpp"
#include "fountainer/logging/logger.hpp"

namespace fountainer {

namespace {

// Logger-Kategorie aller Meldungen dieser Datei.
constexpr const char* kLogCat = "DATAPOINTS";

// dp_read-Antworten decodieren: bekannte Namen typisieren, unbekannte
// sammeln (neuere Firmware ist KEIN Fehler — Konzept §31.3).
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

// Vorpruefung einer dp_read-Namensliste ohne Netzwerk: eine leere Liste
// (EmptySelection) und Namen ausserhalb des Katalogs (UnknownDatapoint,
// erster Treffer) werden abgelehnt.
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

// Antwort eines dp_read in einen Snapshot uebersetzen: "dp" traegt die
// Werte, "unknown" die Namen, die das Geraet nicht kennt; beides landet
// im Snapshot.
DatapointSnapshot snapshot_from_read_response(const nlohmann::json& response)
{
    auto snapshot = decode_dp_object(response.value("dp", nlohmann::json::object()));
    for (const auto& entry : response.value("unknown", nlohmann::json::array())) {
        if (entry.is_string()) snapshot.add_unknown(entry.get<std::string>());
    }
    return snapshot;
}

}  // namespace

// Stabile Kleinbuchstaben-Namen fuer Logs/CLI; "?" nur bei einem Wert
// ausserhalb des Enums (z. B. nach fehlerhaftem Cast).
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

// Wie oben fuer die Cache-Qualitaet; "?" bei ungueltigem Enum-Wert.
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

// Gesamter Zustand des Managers. Als shared_ptr gehalten, damit die
// Subscription-Tokens ihn per weak_ptr referenzieren koennen. submit und
// runner werden einmal in bind() gesetzt; cache, staged, subscriptions und
// next_token sind durch mutex geschuetzt.
struct DatapointManager::Impl {
    // Reicht einen Request an die Session weiter (laeuft auf dem IO-Thread).
    SubmitFn submit;
    // Fuehrt Arbeit auf dem IO-Thread aus; Basis der synchronen Wrapper.
    BlockingRunner runner;

    mutable std::mutex mutex;
    // Letzter bekannter Wert je Datenpunktname (transparenter Vergleich fuer
    // die Suche per string_view).
    std::map<std::string, CachedValue, std::less<>> cache;
    // Lokal vorgemerkte, noch nicht geschriebene Werte (stage()/commit()).
    // Als WriteSet gehalten: dessen set() prueft Name, Schreibbarkeit, Typ.
    DatapointWriteSet staged;

    // Eine Anmeldung: token identifiziert sie beim Abmelden.
    struct Slot {
        std::uint64_t token;
        std::string name;   // leer = subscribe_all
        std::function<void(const AnyDatapointChange&)> callback;
    };
    std::vector<Slot> subscriptions;
    // Zuletzt vergebenes Token; wird vor der Vergabe erhoeht (erstes = 1).
    std::uint64_t next_token = 0;

    // Aenderungen einpflegen und die faelligen Callbacks EINSAMMELN — gerufen
    // wird ausserhalb des Locks.
    // Nimmt mutex selbst (nicht mit gehaltenem Lock rufen). Jeder Wert des
    // Snapshots wird Good mit neuem Zeitstempel; benachrichtigt wird nur bei
    // erstem Wert oder Wertaenderung. Die Callbacks werden KOPIERT, ein
    // gleichzeitig abgemeldeter Abonnent kann also noch einmal gerufen werden.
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

            // Alten Wert merken; ein frisch angelegter Eintrag (Unknown)
            // zaehlt immer als Aenderung.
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

            // Aenderung einmal bauen; jeder passende Abonnent bekommt
            // eine Kopie.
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

    // Merkt fuer jeden Abonnenten des Namens (oder subscribe_all) einen
    // Aufruf mit einer Kopie der Aenderung vor. Aufrufer haelt mutex.
    void queue_callbacks(const std::string& name, const AnyDatapointChange& change,
                         std::vector<std::function<void()>>& notifications) const
    {
        for (const auto& slot : subscriptions) {
            if (slot.name.empty() || slot.name == name) {
                notifications.push_back(
                    // Zustellung eines Aufrufs; laeuft spaeter ohne Lock.
                    [callback = slot.callback, change] { callback(change); });
            }
        }
    }

    // Gemeinsamer Einspeiseweg fuer Read-Antwort, Readback und Report:
    // Cache aktualisieren, danach die Abonnenten OHNE Lock rufen.
    void apply(const DatapointSnapshot& snapshot, DatapointSource source,
               std::optional<std::uint32_t> seq)
    {
        for (auto& call : update_cache(snapshot, source, seq)) call();
    }

    // Kopie der vorgemerkten Werte unter dem Lock; gearbeitet (validiert,
    // geschrieben) wird danach ohne Lock auf der Kopie.
    DatapointWriteSet staged_copy() const
    {
        std::lock_guard lock(mutex);
        return staged;
    }
};

// Legt nur den leeren Zustand an; nutzbar wird der Manager erst nach bind().
DatapointManager::DatapointManager() : impl_(std::make_shared<Impl>()) {}
// Hier definiert, weil Impl erst in dieser Datei vollstaendig ist.
DatapointManager::~DatapointManager() = default;

// Setzt die Bruecken zur Session ohne Lock — einmalig durch den Client,
// bevor Requests laufen. Ohne bind() scheitern die synchronen Wrapper mit
// einem internen Fehler; die async_*-Methoden duerfen dann nicht gerufen
// werden (leeres submit).
void DatapointManager::bind(SubmitFn submit, BlockingRunner runner)
{
    impl_->submit = std::move(submit);
    impl_->runner = std::move(runner);
}

// ---------------------------------------------------------------------------
// Async-Kern
// ---------------------------------------------------------------------------

// Baut einen dp_read fuer die Namen und reicht ihn an die Session. Leere
// Liste und unbekannte Namen werden VOR dem Senden abgelehnt (completion
// laeuft dann sofort im Aufrufer). Die Antwort wird decodiert, in den Cache
// uebernommen (Quelle = source), Subscriptions feuern, danach completion.
// Die Antwort-Lambda haelt this: der Manager muss die Antwort ueberleben.
void DatapointManager::async_read(std::vector<std::string> names,
                                  DatapointSource source,
                                  protocol::OperationPriority priority,
                                  ReadCompletion completion,
                                  std::string coalesce_key)
{
    // Vorpruefung ohne Netzwerk.
    if (auto status = check_read_names(names); !status) {
        completion(fail(status.error()));
        return;
    }

    protocol::RequestSpec spec;
    spec.type = "dp_read";
    spec.body = {{"names", names}};
    spec.priority = priority;
    spec.coalesce_key = std::move(coalesce_key);

    impl_->submit(
        std::move(spec),
        // Antwortpfad (IO-Thread): decodieren, Cache fuellen, completion.
        [this, source, completion = std::move(completion)](
            Result<nlohmann::json> response) {
            if (!response) {
                completion(fail(response.error()));
                return;
            }
            // Nur ein JSON-Objekt laesst sich auswerten; alles andere
            // wuerde beim Feldzugriff werfen (IO-Thread).
            if (!response->is_object()) {
                completion(fail(protocol_error(ErrorCode::MalformedMessage,
                                               "dp_read response is not an object")));
                return;
            }
            auto snapshot = snapshot_from_read_response(*response);
            // Erst Cache und Abonnenten, dann der Aufrufer — so sieht die
            // Completion bereits den aktualisierten Cache.
            impl_->apply(snapshot, source, std::nullopt);
            completion(std::move(snapshot));
        });
}

// Liest den kompletten Katalog in EINEM dp_read (interaktive Prioritaet).
// Der Coalesce-Key "read_all" erlaubt dem Dispatcher, gleichzeitig
// wartende Komplettabfragen zusammenzulegen.
void DatapointManager::async_read_all(ReadCompletion completion)
{
    // Konzept §12: IMMER alle kDatapointCount Namen — names=[] lieferte lokal nur
    // die VOLATILE-Punkte.
    std::vector<std::string> names;
    names.reserve(kDatapointCount);
    for (const auto& descriptor : catalog::all()) {
        names.emplace_back(descriptor.name);
    }
    async_read(std::move(names), DatapointSource::ExplicitRead,
               protocol::OperationPriority::InteractiveRead, std::move(completion),
               "read_all");
}

// Validiert das Set lokal (bei Fehler sofortige completion, kein Request)
// und kodiert die Werte ins Wire-JSON. catalog::find() kann hier nicht
// nullptr liefern: das WriteSet nimmt nur Katalognamen auf. changes wird
// nur waehrend des Aufrufs gelesen, nicht ueber ihn hinaus gehalten.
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

    // Transport-/Protokollfehler gehen unveraendert an die completion; eine
    // Ablehnung durch das Geraet ist KEIN Fehler, sondern ein WriteResult
    // mit status/errors. JSON-Typfehler der Antwort werden zu
    // MalformedMessage.
    protocol::RequestSpec spec;
    spec.type = "dp_write";
    spec.body = {{"dp", std::move(dp)}};
    spec.priority = protocol::OperationPriority::InteractiveControl;

    impl_->submit(std::move(spec),
                  // Antwortpfad (IO-Thread): Ergebnis parsen, completion.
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

// dp_write_result in ein WriteResult uebersetzen; der Readback landet im
// Cache (Quelle WriteReadback) und loest Subscriptions aus. Wirft bei
// falsch typisierten Feldern (der Aufrufer faengt das ab).
WriteResult DatapointManager::parse_write_result(const nlohmann::json& message)
{
    WriteResult result;
    result.status = message.value("status", std::string{});
    // Fehler je Datenpunkt: {"Name": "Grund"}; Nicht-Strings als JSON-Text.
    if (const auto it = message.find("errors"); it != message.end() && it->is_object()) {
        for (const auto& [name, reason] : it->items()) {
            result.errors.push_back(
                WriteError{name, reason.is_string() ? reason.get<std::string>()
                                                    : reason.dump()});
        }
    }
    // Einzelfehler ("error":"unknown_command"-Stil) ebenfalls aufnehmen.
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

    // Readback ausnutzen (Konzept §11.4): kein zusaetzlicher dp_read noetig.
    if (const auto it = message.find("readback"); it != message.end() && it->is_object()) {
        result.readback = decode_dp_object(*it);
        impl_->apply(result.readback, DatapointSource::WriteReadback, std::nullopt);
    }
    return result;
}

// ---------------------------------------------------------------------------
// Synchrone Wrapper
// ---------------------------------------------------------------------------

// Blockierender Wrapper um async_read: startet den Request ueber den
// BlockingRunner auf dem IO-Thread und wartet auf die Completion. Vom
// IO-Thread selbst gerufen liefert der Runner einen Fehler statt Deadlock.
Result<DatapointSnapshot> DatapointManager::read_names(std::vector<std::string> names)
{
    return detail::sync_wait<DatapointSnapshot>(
        impl_->runner,
        // Startet den Read auf dem IO-Thread; done liefert das Ergebnis.
        [this, names = std::move(names)](
            std::function<void(Result<DatapointSnapshot>)> done) mutable {
            async_read(std::move(names), DatapointSource::ExplicitRead,
                       protocol::OperationPriority::InteractiveRead,
                       std::move(done));
        });
}

// Blockierender Wrapper um async_read_all (gleiche Regeln wie read_names).
Result<DatapointSnapshot> DatapointManager::read_all()
{
    return detail::sync_wait<DatapointSnapshot>(
        impl_->runner,
        // Startet den Komplett-Read auf dem IO-Thread.
        [this](std::function<void(Result<DatapointSnapshot>)> done) {
            async_read_all(std::move(done));
        });
}

// Einzelwert ueber die dynamische API: liest genau einen Namen und holt
// ihn aus dem Snapshot. Fehlt er dort (Geraet kennt ihn nicht oder der
// Wert war nicht decodierbar), gibt es UnknownDatapoint.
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

// Blockierender Wrapper um async_write. changes darf per Referenz in die
// Lambda: async_write liest das Set vollstaendig, waehrend der Aufrufer
// hier noch blockiert.
Result<WriteResult> DatapointManager::write(const DatapointWriteSet& changes)
{
    return detail::sync_wait<WriteResult>(
        impl_->runner,
        // Startet den Write auf dem IO-Thread.
        [this, &changes](std::function<void(Result<WriteResult>)> done) {
            async_write(changes, std::move(done));
        });
}

// Dynamisches Schreiben eines Einzelwerts: Name/Schreibbarkeit/Typ prueft
// DatapointWriteSet::set(), den Wertebereich danach async_write.
Result<WriteResult> DatapointManager::write(std::string_view name, DatapointValue value)
{
    DatapointWriteSet changes;
    if (auto status = changes.set(name, std::move(value)); !status) {
        return fail(status.error());
    }
    return write(changes);
}

// ---------------------------------------------------------------------------
// Cache
// ---------------------------------------------------------------------------

// Kopie des Cache-Eintrags unter dem Lock (von jedem Thread aufrufbar).
// nullopt, solange noch nie ein Wert empfangen wurde; Stale-Eintraege
// werden geliefert, der Aufrufer bewertet quality selbst.
std::optional<CachedValue> DatapointManager::cached_raw(std::string_view name) const
{
    std::lock_guard lock(impl_->mutex);
    const auto it = impl_->cache.find(name);
    if (it == impl_->cache.end() || it->second.quality == DataQuality::Unknown) {
        return std::nullopt;
    }
    return it->second;
}

// Konsistente Momentaufnahme aller je empfangenen Werte (auch Stale) unter
// einem einzigen Lock; Metadaten wie Quelle/Zeitstempel gehen dabei verloren.
DatapointSnapshot DatapointManager::cached_snapshot() const
{
    DatapointSnapshot snapshot;
    std::lock_guard lock(impl_->mutex);
    for (const auto& [name, entry] : impl_->cache) {
        if (entry.quality != DataQuality::Unknown) snapshot.set(name, entry.value);
    }
    return snapshot;
}

// ---------------------------------------------------------------------------
// Staging/Commit
// ---------------------------------------------------------------------------

// Merkt einen Wert rein lokal vor (kein Netzwerk). Geprueft werden nur
// Name, Schreibbarkeit und Wire-Typ (durch DatapointWriteSet::set());
// Wertebereich und Cross-Field-Regeln prueft erst validate_staged(). Ein
// erneutes stage() ueberschreibt.
Status DatapointManager::stage(std::string_view name, DatapointValue value)
{
    std::lock_guard lock(impl_->mutex);
    return impl_->staged.set(name, std::move(value));
}

// True, sobald mindestens ein Wert vorgemerkt ist (unter dem Lock).
bool DatapointManager::has_staged_changes() const
{
    std::lock_guard lock(impl_->mutex);
    return !impl_->staged.empty();
}

// Zwei Stufen auf einer Kopie des Stagings (kein Lock waehrend der
// Pruefung): erst jeder vorgemerkte Wert einzeln gegen seinen Deskriptor,
// dann die Cross-Field-Regeln (staged Werte, Rest aus dem Cache). Erster
// Verstoss wird zurueckgegeben; ohne Staging zaehlt nur der Cache.
Status DatapointManager::validate_staged() const
{
    const DatapointWriteSet changes = impl_->staged_copy();
    // Leeres Staging ist hier kein Fehler (validate() meldete EmptySelection).
    if (!changes.empty()) {
        if (auto status = changes.validate(); !status) return status;
    }
    return validate_constraints(changes);
}

// Cross-Field-Regeln fuer ein WriteSet: dessen Werte haben Vorrang,
// fehlende Operanden liefert der Cache. Einzelwertgrenzen prueft diese
// Funktion NICHT (das macht DatapointWriteSet::validate()).
Status DatapointManager::validate_constraints(const DatapointWriteSet& changes) const
{
    return check_cross_constraints(
        // Fallback-Lookup: Zahlenwert aus dem Cache, sonst unbekannt.
        changes, [this](std::string_view name) -> std::optional<double> {
            const auto cached = cached_raw(name);
            return cached ? numeric_of(cached->value) : std::nullopt;
        });
}

// Staged Werte als EIN atomarer dp_write; verworfen wird erst nach
// "applied", bei Ablehnung bleiben sie zum Korrigieren stehen.
Result<WriteResult> DatapointManager::commit()
{
    // Geschrieben wird auf einer Kopie ohne Lock (write() blockiert auf
    // das Netzwerk).
    const DatapointWriteSet changes = impl_->staged_copy();
    if (changes.empty()) {
        return fail(validation_error(ErrorCode::EmptySelection,
                                     "no staged changes to commit"));
    }
    auto result = write(changes);
    if (result && result->applied()) {
        // Erst nach Geraetebestaetigung verwerfen — bei "rejected" bleibt
        // das Staging fuer eine Korrektur durch die Anwendung erhalten.
        discard_staged();
    }
    return result;
}

// Verwirft alle vorgemerkten Werte, ohne etwas zu senden.
void DatapointManager::discard_staged()
{
    std::lock_guard lock(impl_->mutex);
    impl_->staged.clear();
}

// ---------------------------------------------------------------------------
// Subscriptions
// ---------------------------------------------------------------------------

// Traegt den Callback unter einem neuen Token ein; leerer Name bedeutet
// "alle Datenpunkte". Der Name wird nicht gegen den Katalog geprueft. Die
// zurueckgegebene Subscription traegt eine Abmelde-Lambda, die den Eintrag
// unter dem Lock wieder entfernt. Da Callbacks ohne Lock zugestellt
// werden, darf auch aus einem Callback heraus an-/abgemeldet werden.
Subscription DatapointManager::subscribe_raw(
    std::string_view name, std::function<void(const AnyDatapointChange&)> callback)
{
    std::lock_guard lock(impl_->mutex);
    const std::uint64_t token = ++impl_->next_token;
    impl_->subscriptions.push_back(
        Impl::Slot{token, std::string(name), std::move(callback)});
    // weak: das Token darf den Manager ueberleben (Abmelden wird No-op).
    // Abmelde-Lambda: entfernt den Eintrag mit diesem Token unter dem Lock.
    return Subscription([weak = std::weak_ptr<Impl>(impl_), token] {
        auto impl = weak.lock();
        if (!impl) return;
        std::lock_guard inner(impl->mutex);
        std::erase_if(impl->subscriptions,
                      // Trifft genau den Eintrag dieser Anmeldung.
                      [token](const Impl::Slot& slot) { return slot.token == token; });
    });
}

// Weiterleitung mit leerem Namen = Abonnement auf jede Cacheaenderung.
Subscription DatapointManager::subscribe_all(
    std::function<void(const AnyDatapointChange&)> callback)
{
    return subscribe_raw({}, std::move(callback));
}

// ---------------------------------------------------------------------------
// Einspeisung
// ---------------------------------------------------------------------------

// Uebernimmt das dp-Objekt eines (unaufgeforderten) Reports: decodieren,
// Cache mit Sequenznummer aktualisieren, Abonnenten ohne Lock rufen.
// Laeuft auf dem IO-Thread; der Snapshot enthaelt auch unbekannte Namen.
DatapointSnapshot DatapointManager::ingest_report(const nlohmann::json& dp,
                                                  DatapointSource source,
                                                  std::optional<std::uint32_t> sequence)
{
    auto snapshot = decode_dp_object(dp);
    impl_->apply(snapshot, source, sequence);
    return snapshot;
}

// Stuft alle Good-Eintraege auf Stale herab; Werte und Zeitstempel bleiben.
// Abonnenten werden dabei NICHT benachrichtigt (kein Wertwechsel).
void DatapointManager::mark_all_stale()
{
    std::lock_guard lock(impl_->mutex);
    for (auto& [name, entry] : impl_->cache) {
        (void)name;
        if (entry.quality == DataQuality::Good) entry.quality = DataQuality::Stale;
    }
}

}  // namespace fountainer
