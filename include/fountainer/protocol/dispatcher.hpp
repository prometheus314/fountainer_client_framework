// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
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
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include <fountainer/result.hpp>

namespace fountainer::protocol {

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

std::string_view to_string(OperationPriority priority) noexcept;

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
    double requests_per_second = 4.0;
    double burst = 8.0;
    std::size_t max_in_flight = 4;
};

struct DispatcherMetrics {
    std::uint64_t submitted = 0;
    std::uint64_t sent = 0;
    std::uint64_t completed = 0;
    std::uint64_t timeouts = 0;
    std::uint64_t send_failures = 0;
    std::uint64_t disconnect_failures = 0;
    std::uint64_t coalesced = 0;
    std::uint64_t rate_limit_deferrals = 0;
    std::uint64_t unexpected_responses = 0;
    std::size_t in_flight = 0;
    std::size_t queued = 0;
};

class RequestDispatcher {
public:
    // Kodiert (Envelope, msg_id, ggf. Signatur) und sendet; liefert die
    // msg_id oder einen Fehler. Wird von der ControllerSession gestellt.
    using EncodeAndSend = std::function<Result<std::string>(const RequestSpec&)>;
    using WarningHandler = std::function<void(std::string reason, std::string type)>;

    explicit RequestDispatcher(
        EncodeAndSend send, RateBudget budget = {},
        std::chrono::milliseconds default_timeout = std::chrono::milliseconds{10000});

    void set_warning_handler(WarningHandler handler);
    void set_budget(RateBudget budget) { budget_ = budget; }
    void set_default_timeout(std::chrono::milliseconds timeout)
    {
        default_timeout_ = timeout;
    }

    // Der Handler wird IMMER genau einmal gerufen — auch bei Timeout,
    // Disconnect oder Cancel.
    void submit(RequestSpec spec, ResponseHandler handler, TimePoint now);

    // true, wenn die Nachricht als Antwort auf einen offenen Request
    // konsumiert wurde. false ⇒ spontanes Ereignis, gehoert der Session.
    bool on_message(const nlohmann::json& message);

    // Deadlines pruefen und wartende Requests im Rahmen des Budgets senden.
    void tick(TimePoint now);

    // Verbindung weg: alle offenen und wartenden Requests scheitern lassen.
    void fail_all(const Error& error);

    // Blockiert neue Sendungen (z. B. waehrend des Handshakes).
    void set_sending_enabled(bool enabled) { sending_enabled_ = enabled; }

    [[nodiscard]] DispatcherMetrics metrics() const;
    [[nodiscard]] std::size_t in_flight() const noexcept { return pending_.size(); }
    [[nodiscard]] std::size_t queued() const noexcept { return queue_.size(); }

private:
    struct Waiting {
        RequestSpec spec;
        std::vector<ResponseHandler> handlers;   // >1 nach Coalescing
        TimePoint deadline;
        std::uint64_t sequence;                  // FIFO innerhalb einer Prio
    };

    struct Pending {
        std::string type;
        std::vector<ResponseHandler> handlers;
        TimePoint deadline;
    };

    void refill(TimePoint now);
    void drain(TimePoint now);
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
