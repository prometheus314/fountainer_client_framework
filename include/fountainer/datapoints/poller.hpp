// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// DatapointPoller (Konzept §13): EIN Scheduler statt eines Timers pro Datenpunkt.
//
//   - faellige Datenpunkte werden pro Tick gesammelt und zu wenigen
//     dp_read-Requests gebuendelt (Coalescing),
//   - Requests laufen mit Prioritaet Polling — Benutzeraktionen ueberholen,
//   - das Rate-Budget des Dispatchers haelt die Firmwaregrenze (5 Frames/s)
//     ein; der Poller stapelt nichts auf (in-flight ⇒ skip, §13.7),
//   - Deadlines kommen aus dem geplanten Zeitraster, verpasste Zyklen
//     werden uebersprungen, nicht nachgeholt (§13.8),
//   - ist laenger nichts gesendet worden, erzeugt der Poller einen
//     Fountain-Keepalive (dp_read System_Uptime), weil die Firmware nur
//     EMPFANGENE Textframes gegen ihr 300-s-Idle-Timeout zaehlt (§21.1).
//
// Bewusst ohne eigenen Timer: der Client ruft tick(now) auf dem IO-Thread.
#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <fountainer/datapoints/manager.hpp>

namespace fountainer {

// Zaehler des Pollers seit seiner Erzeugung (werden nie zurueckgesetzt).
struct PollStats {
    std::uint64_t cycles = 0;             // Ticks mit mindestens einem Request
    // Abgesetzte dp_read-Requests (ohne Keepalives).
    std::uint64_t requests = 0;
    std::uint64_t coalesced_points = 0;   // Punkte, die sich einen Request teilen
    // Faellige Punkte, die ausgelassen wurden, weil ihr voriger Read noch lief.
    std::uint64_t skipped_inflight = 0;
    std::uint64_t missed_deadlines = 0;   // uebersprungene Zyklen
    // Angestossene Fountain-Keepalives.
    std::uint64_t keepalives = 0;
    // Fehlgeschlagene Poll-Requests (Keepalive-Fehler zaehlen nicht mit).
    std::uint64_t failures = 0;
};

// Zyklisches Lesen ueber den DatapointManager; Ergebnisse landen in dessen
// Cache (Quelle PeriodicPoll) und loesen Subscriptions aus. Konfiguration,
// Lebenszyklus und stats() sind threadsicher (interner Mutex); tick()
// gehoert auf den IO-Thread. Der Manager muss den Poller ueberleben, und
// der Poller muss leben, bis seine laufenden Reads abgeschlossen sind.
class DatapointPoller {
public:
    // Monotone Uhr des Zeitrasters.
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    // Startet angehalten und ohne Eintraege; erst start()/start_defaults()
    // aktiviert das Polling.
    explicit DatapointPoller(DatapointManager& manager);
    ~DatapointPoller();
    DatapointPoller(const DatapointPoller&) = delete;
    DatapointPoller& operator=(const DatapointPoller&) = delete;

    // ------------------------------------------------------------------
    // Konfiguration (vor oder nach start() erlaubt)
    // ------------------------------------------------------------------

    // Traegt die Datenpunkte mit festem Intervall ein bzw. aendert ihr
    // Intervall (ein once()-Eintrag wird dabei zum zyklischen). Das Raster
    // wird neu aufgesetzt: beim naechsten Tick sind alle Eintraege faellig.
    template <ReadableDatapoint... DP>
    void every(std::chrono::milliseconds interval, const DP&... datapoints)
    {
        (add(std::string(datapoints.name), interval), ...);
    }

    // Dynamische Variante: unbekannte/nicht lesbare Namen -> Fehler, dann
    // wird KEIN Name uebernommen. Intervall 0 = bei jedem Tick (ca. 100 ms).
    Status every(std::chrono::milliseconds interval,
                 const std::vector<std::string>& names);

    // Einmalig nach start() bzw. nach jedem Reconnect-Resync.
    template <ReadableDatapoint... DP>
    void once(const DP&... datapoints)
    {
        (add_once(std::string(datapoints.name)), ...);
    }

    // Entfernt die Datenpunkte aus dem Zeitplan (auch once()-Eintraege);
    // unbekannte Eintraege werden ignoriert.
    template <AnyDatapoint... DP>
    void disable(const DP&... datapoints)
    {
        (remove(std::string(datapoints.name)), ...);
    }

    // Poll-Klassen-Defaults aus dem generierten Katalog aktivieren
    // (Realtime 1 s, Status 5 s, Config 60 s, OnConnect einmal; §13.3).
    // Ueberschreibt vorhandene Eintraege dieser Punkte und ruft start().
    void start_defaults();

    // Intervall einer Poll-Klasse; wirkt beim naechsten start_defaults(),
    // nicht auf bereits eingetragene Punkte.
    void set_class_interval(PollClass poll_class, std::chrono::milliseconds interval);

    // Fountain-Keepalive-Intervall (0 = aus). Default 240 s — unter dem
    // 300-s-Idle-Timeout der Firmware.
    void set_keepalive(std::chrono::seconds interval);

    // ------------------------------------------------------------------
    // Lebenszyklus
    // ------------------------------------------------------------------

    // Schaltet das Polling ein, hebt eine Pause auf und setzt das Raster
    // neu auf (alles sofort faellig).
    void start();
    // Haelt an, ohne den Zeitplan zu verwerfen (auch kein Keepalive).
    void pause();
    // Hebt die Pause auf und setzt das Raster neu auf; startet einen
    // gestoppten Poller nicht.
    void resume();
    // Schaltet das Polling ab; Zeitplan, once-Marker und Statistik bleiben.
    void stop();

    // true nur, wenn gestartet UND nicht pausiert.
    [[nodiscard]] bool running() const noexcept;

    // Nach Reconnect: Raster neu aufsetzen, OnConnect-Punkte erneut lesen.
    void on_reconnected();

    // Kopie der Zaehler (threadsicher).
    [[nodiscard]] PollStats stats() const;

    // Vom Client auf dem IO-Thread getrieben. last_tx = letzter gesendeter
    // Frame der Session (fuer die Keepalive-Entscheidung).
    // Sammelt die faelligen Punkte und liest sie in Requests zu hoechstens
    // 100 Namen (Prioritaet Polling). Ist nichts faellig und last_tx zu alt,
    // geht stattdessen der Keepalive raus. Gestoppt/pausiert: No-op.
    void tick(TimePoint now, TimePoint last_tx);

    // Naechster relevanter Zeitpunkt (fuer die Timerprogrammierung des
    // Clients); TimePoint::max() wenn nichts ansteht.
    [[nodiscard]] TimePoint next_deadline(TimePoint now) const;

private:
    // Ungepruefte Eintragspflege hinter every()/once()/disable().
    // Traegt name zyklisch ein bzw. aendert das Intervall; Raster neu.
    void add(std::string name, std::chrono::milliseconds interval);
    // Traegt name als Einmal-Lesung ein; Raster neu.
    void add_once(std::string name);
    // Entfernt name aus dem Zeitplan; unbekannte Namen sind ein No-op.
    void remove(const std::string& name);

    // Sendeschritt von tick(): Keepalive als dp_read System_Uptime.
    void send_keepalive();
    // Sendeschritt von tick(): faellige Namen in Bloecken als dp_read.
    void send_poll_requests(const std::vector<std::string>& due);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fountainer
