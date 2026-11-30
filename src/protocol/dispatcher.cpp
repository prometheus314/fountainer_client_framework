// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementierung des RequestDispatchers: Queue, Prioritaeten, Rate-Budget,
// Deadlines.
#include "fountainer/protocol/dispatcher.hpp"

#include <algorithm>
#include <utility>

#include "fountainer/protocol/fountain_messages.hpp"

namespace fountainer::protocol {

// Der Token-Bucket startet voll (burst), damit die ersten Requests nach dem
// Start ohne Wartezeit hinausgehen.
RequestDispatcher::RequestDispatcher(EncodeAndSend send, RateBudget budget,
                                     std::chrono::milliseconds default_timeout)
    : send_(std::move(send)),
      budget_(budget),
      default_timeout_(default_timeout),
      tokens_(budget.burst)
{
}

// Empfaenger fuer nicht-fatale Auffaelligkeiten (verspaetete Antwort,
// unerwarteter Antworttyp); ohne Handler entfallen diese Meldungen.
void RequestDispatcher::set_warning_handler(WarningHandler handler)
{
    warning_ = std::move(handler);
}

// Liefert ein Ergebnis an alle Handler eines Requests (mehrere nach
// Coalescing) und leert die Liste — so kann kein Handler zweimal gerufen
// werden. Leere Handler werden uebersprungen.
void RequestDispatcher::complete(std::vector<ResponseHandler>& handlers,
                                 const Result<nlohmann::json>& result)
{
    // Kopie ziehen und leeren, BEVOR gerufen wird: ein Handler darf im
    // Callback neue Requests absetzen.
    auto taken = std::move(handlers);
    handlers.clear();
    for (auto& handler : taken) {
        if (handler) handler(result);
    }
}

// Request einreihen (oder mit einem wartenden gleichen coalesce_key
// zusammenlegen) und sofort im Rahmen des Budgets senden.
void RequestDispatcher::submit(RequestSpec spec, ResponseHandler handler,
                               TimePoint now)
{
    metrics_.submitted++;
    const auto timeout = spec.timeout.value_or(default_timeout_);

    // Coalescing: identische, noch nicht gesendete Anfrage anhaengen statt
    // eine zweite zu erzeugen (Konzept §13.7).
    if (!spec.coalesce_key.empty()) {
        // Wartender Request mit demselben Schluessel?
        const auto it = std::find_if(
            queue_.begin(), queue_.end(), [&](const Waiting& waiting) {
                return waiting.spec.coalesce_key == spec.coalesce_key;
            });
        if (it != queue_.end()) {
            it->handlers.push_back(std::move(handler));
            // Die dringendere Prioritaet gewinnt.
            if (spec.priority < it->spec.priority) it->spec.priority = spec.priority;
            it->deadline = std::max(it->deadline, now + timeout);
            metrics_.coalesced++;
            return;
        }
    }

    // Neuer Eintrag; die Sequenznummer haelt die FIFO-Reihenfolge innerhalb
    // einer Prioritaet fest.
    Waiting waiting;
    waiting.deadline = now + timeout;
    waiting.sequence = ++sequence_;
    waiting.handlers.push_back(std::move(handler));
    waiting.spec = std::move(spec);
    queue_.push_back(std::move(waiting));

    // Sofort versuchen — bei freiem Budget kostet ein Request keine Latenz.
    tick(now);
}

// Token-Bucket nachfuellen: pro vergangener Sekunde requests_per_second
// Tokens, gedeckelt auf burst. Der erste Aufruf setzt nur den Zeitanker;
// eine nicht fortgeschrittene Uhr aendert nichts.
void RequestDispatcher::refill(TimePoint now)
{
    if (!refill_initialised_) {
        last_refill_ = now;
        refill_initialised_ = true;
        return;
    }
    const auto elapsed = std::chrono::duration<double>(now - last_refill_).count();
    if (elapsed <= 0.0) return;
    last_refill_ = now;
    tokens_ = std::min(budget_.burst,
                       tokens_ + elapsed * budget_.requests_per_second);
}

// Sendet wartende Requests strikt nach Prioritaet (FIFO je Stufe), solange
// Tokens und max_in_flight es erlauben; reentrant-sicher ueber draining_.
void RequestDispatcher::drain()
{
    if (!sending_enabled_ || draining_) return;

    // Ein Handler darf im Callback neue Requests absetzen; der aeussere
    // drain() raeumt sie danach ab (kein rekursives Senden).
    draining_ = true;
    // Setzt draining_ auf jedem Weg aus der Funktion zurueck (auch bei
    // einer Exception aus send_ oder einem Handler).
    struct Guard {
        bool& flag;
        ~Guard() { flag = false; }
    } guard{draining_};

    while (!queue_.empty() && pending_.size() < budget_.max_in_flight) {
        // Budget erschoepft: der Rest wartet auf den naechsten tick().
        if (tokens_ < 1.0) {
            metrics_.rate_limit_deferrals++;
            return;
        }

        // Strikte Prioritaet, innerhalb einer Prioritaet FIFO.
        const auto next = std::min_element(
            queue_.begin(), queue_.end(), [](const Waiting& a, const Waiting& b) {
                if (a.spec.priority != b.spec.priority) {
                    return a.spec.priority < b.spec.priority;
                }
                return a.sequence < b.sequence;
            });

        Waiting waiting = std::move(*next);
        queue_.erase(next);

        // Sendefehler (nicht verbunden, Frame zu gross, ...) gehen sofort
        // an die Handler; es wird kein Token verbraucht und kein Retry
        // versucht.
        auto sent = send_(waiting.spec);
        if (!sent) {
            metrics_.send_failures++;
            const Result<nlohmann::json> failure{unexpected_t{sent.error()}};
            complete(waiting.handlers, failure);
            continue;
        }

        // Gesendet: unter der gelieferten msg_id als offen vormerken.
        tokens_ -= 1.0;
        metrics_.sent++;
        Pending pending;
        pending.type = waiting.spec.type;
        pending.handlers = std::move(waiting.handlers);
        // Die Deadline bleibt das Gesamtbudget ab submit(); eine Wartezeit
        // in der Queue verlaengert sie NICHT (die Anwendung hat eine
        // Antwortzeit zugesagt bekommen, keine Sendezeit).
        pending.deadline = waiting.deadline;
        pending_.emplace(std::move(*sent), std::move(pending));
    }
}

// Deadlines wartender und offener Requests pruefen (Timeout-Fehler),
// danach Tokens nachfuellen und weiter senden.
void RequestDispatcher::tick(TimePoint now)
{
    refill(now);

    // Abgelaufene Eintraege ZUERST aus beiden Containern nehmen und die
    // Handler erst danach rufen: ein Timeout-Handler darf neue Requests
    // absetzen, und submit() ruft tick() rekursiv auf. Liefen die Handler
    // schon waehrend der Iteration, saehe der verschachtelte tick() den
    // Eintrag erneut bzw. entwertete die Iteratoren der aeusseren Schleife.
    struct Expired {
        std::string type;
        std::vector<ResponseHandler> handlers;
    };
    std::vector<Expired> expired;

    // 1) Wartende Requests, deren Budget schon vor dem Senden abgelaufen ist.
    for (auto it = queue_.begin(); it != queue_.end();) {
        if (it->deadline <= now) {
            expired.push_back({it->spec.type, std::move(it->handlers)});
            it = queue_.erase(it);
        } else {
            ++it;
        }
    }

    // 2) Offene Requests ohne Antwort.
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (it->second.deadline <= now) {
            expired.push_back(
                {std::move(it->second.type), std::move(it->second.handlers)});
            it = pending_.erase(it);
        } else {
            ++it;
        }
    }

    // 3) Jetzt erst melden; beide Container sind konsistent.
    metrics_.timeouts += expired.size();
    for (auto& entry : expired) {
        const Result<nlohmann::json> failure{
            unexpected_t{timeout_error(entry.type)}};
        complete(entry.handlers, failure);
    }

    drain();
}

// Korrelation ueber in_reply_to; ein unerlaubter Antworttyp laesst den
// Request mit UnexpectedResponseType scheitern.
bool RequestDispatcher::on_message(const nlohmann::json& message)
{
    const std::string in_reply_to = message.value("in_reply_to", std::string{});
    if (in_reply_to.empty()) return false;

    const auto it = pending_.find(in_reply_to);
    if (it == pending_.end()) {
        // Verspaeteter Nachzuegler nach einem Timeout — kein Fehler, aber
        // sichtbar machen.
        if (warning_) {
            warning_("response for an unknown or expired request",
                     message.value("type", std::string{}));
        }
        return true;   // konsumiert: es ist definitiv kein spontanes Ereignis
    }

    const std::string type = message.value("type", std::string{});
    const MessageMeta* request_meta = find_meta(it->second.type);

    // Eintrag entfernen, BEVOR die Handler laufen: sie duerfen neue
    // Requests absetzen, und eine doppelte Antwort findet nichts mehr.
    auto handlers = std::move(it->second.handlers);
    const std::string request_type = it->second.type;
    pending_.erase(it);

    if (request_meta != nullptr && !request_meta->accepts_response(type)) {
        // Antworttyp wird erzwungen (Konzept §4 D) — sonst laufen falsch
        // korrelierte Nachrichten unbemerkt in die Domaenenschicht.
        metrics_.unexpected_responses++;
        if (warning_) warning_("unexpected response type for " + request_type, type);
        Error error = protocol_error(ErrorCode::UnexpectedResponseType,
                                     request_type + " was answered with '" + type +
                                         "'");
        error.operation = request_type;
        const Result<nlohmann::json> failure{unexpected_t{std::move(error)}};
        complete(handlers, failure);
        return true;
    }

    // Erfolg heisst nur "Antwort passenden Typs empfangen" — auch ein
    // status "rejected" des Geraets kommt hier als Erfolg an.
    metrics_.completed++;
    const Result<nlohmann::json> success{message};
    complete(handlers, success);
    return true;
}

// Beendet alle offenen und wartenden Requests mit demselben Fehler
// (Verbindungsabbruch, Session-Abbruch). Beide Container werden vorher
// geleert, damit Handler gefahrlos neue Requests einreihen koennen; diese
// sind vom Fehler nicht mehr betroffen.
void RequestDispatcher::fail_all(const Error& error)
{
    auto pending = std::exchange(pending_, {});
    auto queue = std::exchange(queue_, {});

    metrics_.disconnect_failures += pending.size() + queue.size();

    const Result<nlohmann::json> failure{unexpected_t{error}};
    for (auto& [msg_id, entry] : pending) {
        (void)msg_id;
        complete(entry.handlers, failure);
    }
    for (auto& entry : queue) {
        complete(entry.handlers, failure);
    }
}

// Momentaufnahme der Zaehler; in_flight und queued werden beim Abruf aus
// den aktuellen Containergroessen ergaenzt.
DispatcherMetrics RequestDispatcher::metrics() const
{
    DispatcherMetrics out = metrics_;
    out.in_flight = pending_.size();
    out.queued = queue_.size();
    return out;
}

}  // namespace fountainer::protocol
