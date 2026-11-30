// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// RequestDispatcher (Konzept §20). Ersetzt den frueheren EINEN globalen
// request_timer_ des FountainProtocolHandler durch:
//
//   - eine Deadline PRO Request,
//   - eine Menge erlaubter Antworttypen pro Request,
//   - Prioritaeten (ein Pump-Off steht nie hinter der Polling-Queue),
//   - ein Rate-Budget unterhalb der Firmwaregrenze (5 Frames/s, 3 Strikes
//     in 10 s toeten die Session — local_rate_limit.h),
//   - Cancellation und sauberes Auslaufen aller Requests beim Disconnect.
//
// Bewusst ohne Asio: die Uhr kommt ueber tick(now) herein, damit die
// komplette Logik mit einer Fake-Clock testbar ist.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include <fountainer/result.hpp>

namespace fountainer::protocol {

// Monotone Uhr der Protokollschicht; alle Deadlines sind solche Zeitpunkte.
using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

// Kleinerer Wert = wichtiger.
enum class OperationPriority : std::uint8_t {
    SafetyControl = 0,      // set_state(Off), Not-Aus
    InteractiveControl,     // dp_write, command durch den Benutzer
    InteractiveRead,        // read() durch den Benutzer
    LogTransfer,            // log_read/log_read_prev
    Polling,                // DatapointPoller
    Background,             // Keepalive, Resync
};

// Beschreibung eines Requests: Nachrichtentyp und Body (ohne Envelope),
// dazu Timeout, Prioritaet und optionaler Coalescing-Schluessel.
struct RequestSpec {
    std::string type;                            // "dp_read", "dp_write", ...
    nlohmann::json body = nlohmann::json::object();

    // Gesamtbudget ab submit(); nullopt = Default des Dispatchers
    // (ClientOptions::default_request_timeout).
    std::optional<std::chrono::milliseconds> timeout;
    OperationPriority priority = OperationPriority::InteractiveRead;

    // Zusammenfuehrbar mit einem bereits wartenden Request desselben
    // Schluessels (Poller: gleiche Datenpunkte nicht doppelt anfragen).
    std::string coalesce_key;
};

// Erfolg = Antwort empfangen (auch "rejected"!). Fehler = Timeout,
// Disconnect, Transportfehler, unerwarteter Antworttyp.
using ResponseHandler = std::function<void(Result<nlohmann::json>)>;

// Der Poller darf nicht die gesamte Firmwarekapazitaet belegen — es muss
// Luft fuer Writes, Commands, Log-Pull und Retries bleiben (Konzept §13.5).
struct RateBudget {
    // Token-Bucket: Nachfuellrate und Kapazitaet (der Bucket startet voll);
    // jeder gesendete Request kostet ein Token.
    double requests_per_second = 4.0;
    double burst = 8.0;
    // Hoechstzahl gesendeter Requests, deren Antwort noch aussteht.
    std::size_t max_in_flight = 4;
};

// Zaehler seit Erzeugung des Dispatchers; in_flight/queued sind
// Momentaufnahmen zum Abfragezeitpunkt.
struct DispatcherMetrics {
    std::uint64_t submitted = 0;
    std::uint64_t sent = 0;
    // Mit einer Antwort des erlaubten Typs abgeschlossene Requests.
    std::uint64_t completed = 0;
    std::uint64_t timeouts = 0;
    // Requests, deren Kodieren/Senden fehlschlug (Handler erhielt den Fehler).
    std::uint64_t send_failures = 0;
    // Durch fail_all() abgebrochene offene und wartende Requests.
    std::uint64_t disconnect_failures = 0;
    // submit()-Aufrufe, die an einen wartenden Request angehaengt wurden.
    std::uint64_t coalesced = 0;
    // Sendeversuche, die mangels Token auf einen spaeteren tick() warten.
    std::uint64_t rate_limit_deferrals = 0;
    // Antworten mit einem fuer den Request nicht erlaubten Typ.
    std::uint64_t unexpected_responses = 0;
    std::size_t in_flight = 0;
    std::size_t queued = 0;
};

// Warteschlange, Korrelation (msg_id <-> in_reply_to) und Deadlines aller
// Requests einer Session. Nicht threadsicher: alle Methoden auf einem
// Thread rufen. Handler laufen synchron aus submit()/on_message()/tick()/
// fail_all() und duerfen dabei neue Requests absetzen.
class RequestDispatcher {
public:
    // Kodiert (Envelope, msg_id, ggf. Signatur) und sendet; liefert die
    // msg_id oder einen Fehler. Wird von der ControllerSession gestellt.
    using EncodeAndSend = std::function<Result<std::string>(const RequestSpec&)>;
    // Diagnosehinweis (Grund, Nachrichtentyp): verspaetete Antwort oder
    // unerwarteter Antworttyp.
    using WarningHandler = std::function<void(std::string reason, std::string type)>;

    // default_timeout gilt fuer Requests ohne eigenes RequestSpec::timeout.
    explicit RequestDispatcher(
        EncodeAndSend send, RateBudget budget = {},
        std::chrono::milliseconds default_timeout = std::chrono::milliseconds{10000});

    // Optional; ohne Handler entfallen die Hinweise.
    void set_warning_handler(WarningHandler handler);
    // Neues Budget ab dem naechsten Senden/Nachfuellen; der aktuelle
    // Token-Stand wird nicht angepasst.
    void set_budget(RateBudget budget) { budget_ = budget; }
    // Wirkt nur auf spaeter eingereichte Requests.
    void set_default_timeout(std::chrono::milliseconds timeout)
    {
        default_timeout_ = timeout;
    }

    // Der Handler wird IMMER genau einmal gerufen — auch bei Timeout,
    // Disconnect oder Cancel.
    // Reiht den Request ein und versucht sofort zu senden (tick(now)). Ein
    // nicht leerer coalesce_key haengt den Handler an einen noch wartenden
    // Request desselben Schluessels an; Typ und Body des neuen Aufrufs
    // werden dann verworfen, die dringendere Prioritaet gewinnt.
    void submit(RequestSpec spec, ResponseHandler handler, TimePoint now);

    // true, wenn die Nachricht als Antwort auf einen offenen Request
    // konsumiert wurde. false ⇒ spontanes Ereignis, gehoert der Session.
    // Jede Nachricht mit in_reply_to gilt als konsumiert — auch ein
    // Nachzuegler ohne offenen Request (nur Warnung). Ein laut META-Tabelle
    // nicht erlaubter Antworttyp beendet den Request mit
    // UnexpectedResponseType.
    bool on_message(const nlohmann::json& message);

    // Deadlines pruefen und wartende Requests im Rahmen des Budgets senden.
    void tick(TimePoint now);

    // Verbindung weg: alle offenen und wartenden Requests scheitern lassen.
    void fail_all(const Error& error);

    // Blockiert neue Sendungen (z. B. waehrend des Handshakes).
    // Wartende Requests bleiben in der Queue (ihre Deadline laeuft weiter)
    // und gehen erst beim naechsten submit()/tick() nach der Freigabe raus.
    void set_sending_enabled(bool enabled) { sending_enabled_ = enabled; }

    // Kopie der Zaehler inklusive aktuellem in_flight/queued.
    [[nodiscard]] DispatcherMetrics metrics() const;
    // Anzahl gesendeter Requests, deren Antwort noch aussteht.
    [[nodiscard]] std::size_t in_flight() const noexcept { return pending_.size(); }
    // Anzahl eingereihter, noch nicht gesendeter Requests.
    [[nodiscard]] std::size_t queued() const noexcept { return queue_.size(); }

private:
    // Noch nicht gesendeter Request in der Queue.
    struct Waiting {
        RequestSpec spec;
        std::vector<ResponseHandler> handlers;   // >1 nach Coalescing
        TimePoint deadline;
        std::uint64_t sequence;                  // FIFO innerhalb einer Prio
    };

    // Gesendeter Request, der auf seine Antwort wartet (type = Request-Typ).
    struct Pending {
        std::string type;
        std::vector<ResponseHandler> handlers;
        TimePoint deadline;
    };

    // Token-Bucket anhand der seit dem letzten Aufruf vergangenen Zeit fuellen.
    void refill(TimePoint now);
    // Wartende Requests nach Prioritaet (FIFO je Stufe) senden, solange
    // Tokens und max_in_flight es erlauben.
    void drain();
    // Ruft alle Handler mit result und leert die Liste vorher (reentrant).
    static void complete(std::vector<ResponseHandler>& handlers,
                         const Result<nlohmann::json>& result);

    EncodeAndSend send_;
    RateBudget budget_;
    std::chrono::milliseconds default_timeout_;
    WarningHandler warning_;

    std::vector<Waiting> queue_;                 // klein; strikt prioritaets-
                                                 // sortiert beim Entnehmen
    std::map<std::string, Pending> pending_;     // msg_id -> offener Request
    std::uint64_t sequence_ = 0;

    double tokens_ = 0.0;
    TimePoint last_refill_{};
    bool refill_initialised_ = false;
    bool sending_enabled_ = true;
    bool draining_ = false;

    DispatcherMetrics metrics_{};
};

}  // namespace fountainer::protocol
