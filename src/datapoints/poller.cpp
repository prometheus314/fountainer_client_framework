// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementierung des DatapointPollers: Zeitraster, Coalescing, Keepalive.
#include "fountainer/datapoints/poller.hpp"

#include <algorithm>
#include <mutex>

#include "fountainer/logging/logger.hpp"

namespace fountainer {

namespace {

// Logger-Kategorie aller Meldungen dieser Datei.
constexpr const char* kLogCat = "POLLER";

// Ein dp_read-Request muss unter dem 4096-B-Framelimit bleiben; Envelope,
// Signatur und JSON-Overhead brauchen Platz. Bei Namen bis 25 Zeichen sind
// 100 Namen ≈ 2,8 KB — 100 als Obergrenze ist konservativ und reicht fuer
// den vollen Katalog in einem Zyklus fast immer.
constexpr std::size_t kMaxNamesPerRequest = 100;

}  // namespace

// Gesamter Zustand des Pollers. Alles ausser manager ist durch mutex
// geschuetzt: konfiguriert wird von Anwendungs-Threads, tick() und die
// Antwort-Callbacks laufen auf dem IO-Thread.
struct DatapointPoller::Impl {
    // Fuehrt die dp_read-Requests aus; muss den Poller ueberleben.
    DatapointManager& manager;

    // Zeitplan eines Datenpunkts. Fuer once-Eintraege sind interval und
    // next_due bedeutungslos.
    struct Entry {
        std::chrono::milliseconds interval{};
        // Naechster Rasterpunkt, an dem der Punkt faellig wird.
        TimePoint next_due{};
        // Ein Request fuer diesen Punkt ist unterwegs (dann kein zweiter).
        bool in_flight = false;
        bool once = false;       // OnConnect: einmal pro (Re-)Start
        // once-Punkt wurde in diesem Lauf bereits angefragt (gesetzt beim
        // Absenden, nicht erst bei erfolgreicher Antwort).
        bool once_done = false;
    };

    mutable std::mutex mutex;
    // Zeitplan je Datenpunktname.
    std::map<std::string, Entry> entries;
    // Intervalle der Poll-Klassen, von start_defaults() ausgewertet.
    std::map<PollClass, std::chrono::milliseconds> class_intervals = {
        {PollClass::Realtime, std::chrono::milliseconds(1000)},
        {PollClass::Status, std::chrono::milliseconds(5000)},
        {PollClass::Config, std::chrono::milliseconds(60000)},
    };
    // Sendepause, nach der ein Keepalive erzeugt wird (0 = aus).
    std::chrono::seconds keepalive{240};
    // running = gestartet, paused = voruebergehend angehalten; gepollt wird
    // nur bei running && !paused.
    bool running = false;
    bool paused = false;
    bool raster_dirty = true;   // Raster nach start()/resume()/reconnect neu
    // Zaehler fuer Diagnose; nur unter mutex aendern (stats() liest parallel).
    PollStats stats{};

    explicit Impl(DatapointManager& m) : manager(m) {}

    // Raster neu aufsetzen: alle Punkte sofort faellig, once-Punkte wieder
    // offen. Aufrufer muss mutex halten. in_flight wird ebenfalls geloescht —
    // Antworten noch laufender Requests setzen es spaeter nur erneut zurueck.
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

    // True, wenn tatsaechlich gepollt wird (gestartet und nicht pausiert).
    // Aufrufer muss mutex halten.
    bool active() const { return running && !paused; }

    // Eintrag zyklisch planen bzw. sein Intervall aendern; ein bisheriger
    // once-Eintrag wird zum zyklischen. Aufrufer muss mutex halten.
    void schedule_cyclic(std::string name, std::chrono::milliseconds interval)
    {
        auto& entry = entries[std::move(name)];
        entry.interval = interval;
        entry.once = false;
    }

    // Eintrag als Einmal-Lesung planen (wieder offen). Aufrufer muss mutex
    // halten.
    void schedule_once(std::string name)
    {
        auto& entry = entries[std::move(name)];
        entry.once = true;
        entry.once_done = false;
    }

    // Faelligen Punkt in die Sendeliste aufnehmen und als unterwegs
    // markieren. Laeuft sein voriger Read noch, wird er ausgelassen und
    // gezaehlt — kein Aufstauen (§13.7): der laufende Request deckt den Wert.
    void claim(const std::string& name, Entry& entry, std::vector<std::string>& due)
    {
        if (entry.in_flight) {
            stats.skipped_inflight++;
            return;
        }
        due.push_back(name);
        entry.in_flight = true;
    }

    // Naechsten Rasterpunkt eines soeben faelligen zyklischen Eintrags
    // bestimmen. Die Deadline kommt aus dem RASTER, nicht aus now;
    // verpasste Zyklen werden gezaehlt und uebersprungen statt nachgeholt
    // (§13.8). Intervall <= 0 heisst "bei jedem Tick" (und vermeidet die
    // Division durch 0).
    TimePoint advance(const Entry& entry, TimePoint now)
    {
        if (entry.interval <= std::chrono::milliseconds::zero()) return now;
        const auto next = entry.next_due + entry.interval;
        if (next > now) return next;
        const auto skipped = (now - entry.next_due) / entry.interval;
        stats.missed_deadlines += static_cast<std::uint64_t>(skipped);
        return entry.next_due + (skipped + 1) * entry.interval;
    }

    // Phase 1 eines Ticks: alle jetzt faelligen Namen einsammeln, als
    // unterwegs markieren und die Deadlines fortschreiben. Aufrufer muss
    // mutex halten.
    std::vector<std::string> collect_due(TimePoint now)
    {
        std::vector<std::string> due;
        for (auto& [name, entry] : entries) {
            // Einmal-Punkte: genau ein Versuch pro Rasterneustart.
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

    // Antwort eines Poll-Requests: die Punkte des Blocks wieder freigeben
    // (in_flight = false), egal ob erfolgreich; zwischenzeitlich entfernte
    // Namen werden uebergangen. Fehler werden gezaehlt und geloggt.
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

// Legt den Zustand an; der Poller ist danach gestoppt und ohne Eintraege.
DatapointPoller::DatapointPoller(DatapointManager& manager)
    : impl_(std::make_unique<Impl>(manager))
{
}

// Hier definiert, weil Impl erst in dieser Datei vollstaendig ist. Laufende
// Requests werden nicht abgebrochen.
DatapointPoller::~DatapointPoller() = default;

// Dynamische Variante von every(): prueft die Namen gegen den Katalog und
// traegt sie dann einzeln ueber add() ein (jeweils eigener Lock).
Status DatapointPoller::every(std::chrono::milliseconds interval,
                              const std::vector<std::string>& names)
{
    // Erst alle Namen pruefen, dann eintragen: ein Fehler laesst den
    // Zeitplan unveraendert (keine halb uebernommene Liste).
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

// Traegt einen Punkt zyklisch ein oder aendert sein Intervall; ein
// bisheriger once-Eintrag wird zum zyklischen. Markiert das Raster als
// veraltet — beim naechsten Tick werden dadurch ALLE Punkte sofort faellig.
void DatapointPoller::add(std::string name, std::chrono::milliseconds interval)
{
    std::lock_guard lock(impl_->mutex);
    impl_->schedule_cyclic(std::move(name), interval);
    impl_->raster_dirty = true;
}

// Traegt einen Punkt als Einmal-Lesung ein (bzw. stellt einen zyklischen
// darauf um) und setzt ebenfalls das Raster zurueck.
void DatapointPoller::add_once(std::string name)
{
    std::lock_guard lock(impl_->mutex);
    impl_->schedule_once(std::move(name));
    impl_->raster_dirty = true;
}

// Nimmt den Punkt aus dem Zeitplan; unbekannte Namen sind ein No-op. Eine
// noch ausstehende Antwort findet den Eintrag dann nicht mehr und ignoriert
// ihn. Das Raster der uebrigen Punkte bleibt unveraendert.
void DatapointPoller::remove(const std::string& name)
{
    std::lock_guard lock(impl_->mutex);
    impl_->entries.erase(name);
}

// Aendert nur die Klassentabelle; bestehende Eintraege behalten ihr
// Intervall, bis start_defaults() sie neu aus der Tabelle befuellt.
void DatapointPoller::set_class_interval(PollClass poll_class,
                                         std::chrono::milliseconds interval)
{
    std::lock_guard lock(impl_->mutex);
    impl_->class_intervals[poll_class] = interval;
}

// Setzt die Keepalive-Schwelle; wirkt ab dem naechsten Tick, 0 schaltet ab.
void DatapointPoller::set_keepalive(std::chrono::seconds interval)
{
    std::lock_guard lock(impl_->mutex);
    impl_->keepalive = interval;
}

// Befuellt den Zeitplan aus den Poll-Klassen des Katalogs und startet.
// Bereits vorhandene Eintraege gleichen Namens werden ueberschrieben (auch
// von Hand gesetzte Intervalle), Disabled-Punkte bleiben unberuehrt. Der
// Lock wird vor start() freigegeben, weil start() ihn selbst nimmt.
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

// Schaltet das Polling ein und hebt eine Pause auf. Sendet selbst nichts:
// der naechste tick() setzt das Raster neu auf und liest alles einmal.
void DatapointPoller::start()
{
    std::lock_guard lock(impl_->mutex);
    impl_->running = true;
    impl_->paused = false;
    impl_->raster_dirty = true;
}

// Haelt an, ohne Eintraege anzufassen; laufende Requests kommen noch an.
// Waehrend der Pause entfaellt auch der Keepalive.
void DatapointPoller::pause()
{
    std::lock_guard lock(impl_->mutex);
    impl_->paused = true;
}

// Hebt die Pause auf und setzt das Raster neu (alles sofort faellig, damit
// die waehrend der Pause verpassten Zyklen nicht als verpasst zaehlen).
// Startet einen gestoppten Poller NICHT.
void DatapointPoller::resume()
{
    std::lock_guard lock(impl_->mutex);
    impl_->paused = false;
    impl_->raster_dirty = true;
}

// Schaltet das Polling ab; Zeitplan und Statistik bleiben erhalten, das
// paused-Flag ebenfalls (erst start() loescht es).
void DatapointPoller::stop()
{
    std::lock_guard lock(impl_->mutex);
    impl_->running = false;
}

// True nur, wenn tatsaechlich gepollt wird (gestartet und nicht pausiert).
bool DatapointPoller::running() const noexcept
{
    std::lock_guard lock(impl_->mutex);
    return impl_->active();
}

// Nach einem Reconnect ist der alte Zeitplan wertlos: Raster als veraltet
// markieren, der naechste tick() liest dann alles neu. Aendert running/
// paused nicht.
void DatapointPoller::on_reconnected()
{
    std::lock_guard lock(impl_->mutex);
    impl_->raster_dirty = true;   // once-Punkte werden erneut gelesen
}

// Konsistente Kopie der Zaehler unter dem Lock (von jedem Thread aus).
PollStats DatapointPoller::stats() const
{
    std::lock_guard lock(impl_->mutex);
    return impl_->stats;
}

// Fruehester Faelligkeitszeitpunkt aller Eintraege. Bei veraltetem Raster
// ist das now (der naechste Tick setzt neu auf); erledigte once-Punkte
// zaehlen nicht. Die Keepalive-Frist geht hier NICHT ein. Gestoppt oder
// pausiert: TimePoint::max().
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

// Herzstueck des Pollers (IO-Thread): faellige Punkte sammeln, Raster
// fortschreiben, gebuendelt lesen; ohne faellige Punkte ggf. Keepalive.
void DatapointPoller::tick(TimePoint now, TimePoint last_tx)
{
    std::vector<std::string> due;
    bool need_keepalive = false;

    // Phase 1 (unter dem Lock): faellige Namen einsammeln und Deadlines
    // fortschreiben. Gesendet wird erst nach Freigabe des Locks.
    {
        std::lock_guard lock(impl_->mutex);
        if (!impl_->active()) return;
        if (impl_->raster_dirty) impl_->reset_raster(now);

        due = impl_->collect_due(now);

        // Fountain-Keepalive: nur wenn ohnehin nichts zu senden ist und die
        // Session zu lange still war (§21.1).
        if (due.empty() && impl_->keepalive.count() > 0 &&
            now - last_tx >= impl_->keepalive) {
            need_keepalive = true;
            impl_->stats.keepalives++;   // unter dem Lock: stats() liest parallel
        }
    }

    // Phase 2 (ohne Lock): senden.
    if (need_keepalive) {
        send_keepalive();
        return;
    }
    if (!due.empty()) send_poll_requests(due);
}

// Keepalive als gewoehnlicher dp_read (System_Uptime) mit Hintergrund-
// prioritaet; das Ergebnis interessiert nur fuers Log.
void DatapointPoller::send_keepalive()
{
    impl_->manager.async_read(
        {"System_Uptime"}, DatapointSource::PeriodicPoll,
        protocol::OperationPriority::Background,
        // Ergebnis nur loggen; der Wert landet ohnehin im Cache.
        [](Result<DatapointSnapshot> result) {
            if (!result) {
                log::debug(kLogCat,
                           "keepalive failed: " + result.error().to_string());
            }
        },
        "keepalive");
}

// Coalescing (§13.4): alle faelligen Punkte in moeglichst wenige Requests
// zu hoechstens kMaxNamesPerRequest Namen packen und die Statistik
// fortschreiben. Nicht mit gehaltenem mutex rufen. Die Antwort-Lambda
// haelt this — der Poller muss die Antwort ueberleben.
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
            // Antwort: Punkte des Blocks freigeben, Fehler zaehlen.
            [this, chunk](Result<DatapointSnapshot> result) {
                impl_->on_poll_response(chunk, result);
            });
    }
}

}  // namespace fountainer
