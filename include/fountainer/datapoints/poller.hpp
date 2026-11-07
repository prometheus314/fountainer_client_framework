// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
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

struct PollStats {
    std::uint64_t cycles = 0;             // Ticks mit mindestens einem Request
    std::uint64_t requests = 0;
    std::uint64_t coalesced_points = 0;   // Punkte, die sich einen Request teilen
    std::uint64_t skipped_inflight = 0;
    std::uint64_t missed_deadlines = 0;   // uebersprungene Zyklen
    std::uint64_t keepalives = 0;
    std::uint64_t failures = 0;
};

class DatapointPoller {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    explicit DatapointPoller(DatapointManager& manager);
    ~DatapointPoller();
    DatapointPoller(const DatapointPoller&) = delete;
    DatapointPoller& operator=(const DatapointPoller&) = delete;

    // ------------------------------------------------------------------
    // Konfiguration (vor oder nach start() erlaubt)
    // ------------------------------------------------------------------

    template <ReadableDatapoint... DP>
    void every(std::chrono::milliseconds interval, const DP&... datapoints)
    {
        (add(std::string(datapoints.name), interval), ...);
    }

    Status every(std::chrono::milliseconds interval,
                 const std::vector<std::string>& names);

    // Einmalig nach start() bzw. nach jedem Reconnect-Resync.
    template <ReadableDatapoint... DP>
    void once(const DP&... datapoints)
    {
        (add_once(std::string(datapoints.name)), ...);
    }

    template <AnyDatapoint... DP>
    void disable(const DP&... datapoints)
    {
        (remove(std::string(datapoints.name)), ...);
    }

    // Poll-Klassen-Defaults aus dem generierten Katalog aktivieren
    // (Realtime 1 s, Status 5 s, Config 60 s, OnConnect einmal; §13.3).
    void start_defaults();

    void set_class_interval(PollClass poll_class, std::chrono::milliseconds interval);

    // Fountain-Keepalive-Intervall (0 = aus). Default 240 s — unter dem
    // 300-s-Idle-Timeout der Firmware.
    void set_keepalive(std::chrono::seconds interval);

    // ------------------------------------------------------------------
    // Lebenszyklus
    // ------------------------------------------------------------------

    void start();
    void pause();
    void resume();
    void stop();     // stoppt und entfernt die once-Marker nicht

    [[nodiscard]] bool running() const noexcept;

    // Nach Reconnect: Raster neu aufsetzen, OnConnect-Punkte erneut lesen.
    void on_reconnected();

    [[nodiscard]] PollStats stats() const;

    // Vom Client auf dem IO-Thread getrieben. last_tx = letzter gesendeter
    // Frame der Session (fuer die Keepalive-Entscheidung).
    void tick(TimePoint now, TimePoint last_tx);

    // Naechster relevanter Zeitpunkt (fuer die Timerprogrammierung des
    // Clients); TimePoint::max() wenn nichts ansteht.
    [[nodiscard]] TimePoint next_deadline(TimePoint now) const;

private:
    void add(std::string name, std::chrono::milliseconds interval);
    void add_once(std::string name);
    void remove(const std::string& name);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fountainer
