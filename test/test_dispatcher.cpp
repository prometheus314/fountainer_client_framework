// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// RequestDispatcher mit Fake-Sendefunktion und Fake-Clock: Korrelation und
// erlaubte Antworttypen, Deadlines (pro Request, Default, in der Queue),
// Prioritaeten/FIFO, Coalescing, Token-Bucket, max_in_flight, Sendefehler,
// Reentranz aus Handlern, fail_all und die Setter fuer Budget/Timeout.
#include <catch2/catch_test_macros.hpp>

// Designated Initializers mit Default-Members sind hier Absicht.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <fountainer/protocol/dispatcher.hpp>
#include <fountainer/protocol/fountain_messages.hpp>

using namespace fountainer;
using namespace fountainer::protocol;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

// Minimale Antwortnachricht des Typs type auf den Request msg_id.
json reply(const std::string& msg_id, const std::string& type)
{
    return {{"type", type}, {"in_reply_to", msg_id}};
}

// Dispatcher mit Fake-Sendefunktion und von Hand gestellter Uhr: gesendete
// Requests landen in sent und erhalten die msg_ids "m-1", "m-2", ...
struct Harness {
    std::vector<RequestSpec> sent;
    // false: die Sendefunktion meldet einen geschlossenen Transport.
    bool send_ok = true;
    // Zaehler fuer die vergebenen msg_ids.
    int counter = 0;
    RequestDispatcher dispatcher;
    // Fake-Zeit; laeuft nur ueber advance() weiter.
    TimePoint now = Clock::now();

    // budget und default_timeout gehen unveraendert an den Dispatcher.
    explicit Harness(RateBudget budget = {},
                     std::chrono::milliseconds default_timeout = 10000ms)
        : dispatcher(
              [this](const RequestSpec& spec) -> Result<std::string> {
                  if (!send_ok) {
                      return fail(make_error(ErrorDomain::Disconnected,
                                             ErrorCode::TransportClosed, "down"));
                  }
                  sent.push_back(spec);
                  return "m-" + std::to_string(++counter);
              },
              budget, default_timeout)
    {
    }

    // Reicht einen Request ohne Body und mit Default-Timeout zur aktuellen
    // Fake-Zeit ein; key ist der optionale coalesce_key.
    void submit(std::string type, OperationPriority priority, std::string key = {},
                ResponseHandler handler = [](auto) {})
    {
        dispatcher.submit({.type = std::move(type), .priority = priority,
                           .coalesce_key = std::move(key)},
                          std::move(handler), now);
    }

    // Liefert eine Antwort des Typs type auf den n-ten gesendeten Request
    // (msg_id "m-n").
    void answer(int n, const std::string& type)
    {
        dispatcher.on_message(reply("m-" + std::to_string(n), type));
    }

    // Stellt die Fake-Uhr vor und laesst den Dispatcher Deadlines pruefen
    // und wartende Requests nachsenden.
    void advance(std::chrono::milliseconds delta)
    {
        now += delta;
        dispatcher.tick(now);
    }
};

}  // namespace

// Ein dp_read geht sofort raus; der Handler bleibt offen, bis eine Nachricht
// mit passendem in_reply_to und erlaubtem Typ (dp_report) eintrifft, und
// erhaelt dann ein Erfolg-Result.
TEST_CASE("request completes with the correlated response")
{
    Harness h;
    std::optional<Result<nlohmann::json>> outcome;

    h.dispatcher.submit({.type = "dp_read", .body = {{"names", {"System_Uptime"}}}},
                        [&](Result<nlohmann::json> r) { outcome = std::move(r); },
                        h.now);
    REQUIRE(h.sent.size() == 1);
    CHECK_FALSE(outcome.has_value());

    CHECK(h.dispatcher.on_message(reply("m-1", "dp_report")));
    REQUIRE(outcome.has_value());
    CHECK(outcome->has_value());
}

// Ein dp_write wird mit command_result beantwortet: die Nachricht gilt als
// konsumiert, der Request scheitert aber mit UnexpectedResponseType, damit
// falsch korrelierte Antworten nicht unbemerkt weiterverarbeitet werden.
TEST_CASE("unexpected response type fails the request")
{
    Harness h;
    std::optional<Result<nlohmann::json>> outcome;

    h.dispatcher.submit({.type = "dp_write"},
                        [&](Result<nlohmann::json> r) { outcome = std::move(r); },
                        h.now);
    CHECK(h.dispatcher.on_message(reply("m-1", "command_result")));
    REQUIRE(outcome.has_value());
    REQUIRE_FALSE(outcome->has_value());
    CHECK(outcome->error().code == ErrorCode::UnexpectedResponseType);
}

// Zwei Requests mit eigenem Timeout (5 s und 1 s), beide unbeantwortet:
// nach 1,5 s ist nur der kurze mit RequestTimeout abgelaufen, der lange
// erst nach insgesamt 5,5 s.
TEST_CASE("per-request deadline produces a typed timeout")
{
    Harness h;
    std::optional<Result<nlohmann::json>> slow, fast;

    h.dispatcher.submit({.type = "dp_read", .timeout = 5000ms},
                        [&](Result<nlohmann::json> r) { slow = std::move(r); },
                        h.now);
    h.dispatcher.submit({.type = "command", .timeout = 1000ms},
                        [&](Result<nlohmann::json> r) { fast = std::move(r); },
                        h.now);

    h.advance(1500ms);
    REQUIRE(fast.has_value());        // nur der kurze Request lief ab
    CHECK_FALSE(fast->has_value());
    CHECK(fast->error().code == ErrorCode::RequestTimeout);
    CHECK_FALSE(slow.has_value());

    h.advance(4000ms);
    REQUIRE(slow.has_value());
    CHECK(slow->error().code == ErrorCode::RequestTimeout);
}

// Ein Token pro Sekunde, ein Slot: der erste Poll belegt den Slot, fuenf
// weitere Requests aller uebrigen Prioritaeten warten in bewusst
// vermischter Reihenfolge. Gesendet wird strikt nach Dringlichkeit: Safety,
// InteractiveControl, InteractiveRead, LogTransfer, Background.
TEST_CASE("strict priority: a safety command overtakes everything waiting")
{
    Harness h(RateBudget{.requests_per_second = 1.0, .burst = 1.0, .max_in_flight = 1});
    h.submit("dp_read", OperationPriority::Polling);               // geht sofort raus (1 Token)
    h.submit("dp_read", OperationPriority::Background);
    h.submit("log_read", OperationPriority::LogTransfer);
    h.submit("dp_read", OperationPriority::InteractiveRead);
    h.submit("command", OperationPriority::SafetyControl);
    h.submit("dp_write", OperationPriority::InteractiveControl);
    REQUIRE(h.sent.size() == 1);
    CHECK(h.dispatcher.queued() == 5);

    // Antwort frei + 1 Token pro Sekunde: Reihenfolge nach Dringlichkeit.
    std::vector<OperationPriority> order;
    for (int i = 1; i <= 5; i++) {
        h.answer(i, h.sent[static_cast<std::size_t>(i - 1)].type == "command" ? "command_result"
                    : h.sent[static_cast<std::size_t>(i - 1)].type == "dp_write" ? "dp_write_result"
                    : h.sent[static_cast<std::size_t>(i - 1)].type == "log_read" ? "log_batch" : "dp_report");
        h.advance(1000ms);
        REQUIRE(h.sent.size() == static_cast<std::size_t>(i + 1));
        order.push_back(h.sent.back().priority);
    }
    CHECK(order == std::vector<OperationPriority>{OperationPriority::SafetyControl, OperationPriority::InteractiveControl,
                                                  OperationPriority::InteractiveRead, OperationPriority::LogTransfer,
                                                  OperationPriority::Background});
}

// Drei wartende Polls gleicher Prioritaet (Body n = 0..2) hinter einem
// belegten Slot: sie werden in der Reihenfolge des Einreichens gesendet.
TEST_CASE("within one priority the order is FIFO")
{
    Harness h(RateBudget{.requests_per_second = 100.0, .burst = 1.0, .max_in_flight = 1});
    h.submit("dp_read", OperationPriority::Polling, "", [](auto) {});
    for (int i = 0; i < 3; i++) {
        h.dispatcher.submit({.type = "dp_read", .body = {{"n", i}}, .priority = OperationPriority::Polling}, [](auto) {}, h.now);
    }
    for (int i = 0; i < 3; i++) {
        h.answer(i + 1, "dp_report");
        h.advance(100ms);
        CHECK(h.sent.back().body["n"] == i);
    }
}

// Zwei wartende Requests mit Schluessel "k" (Polling/1 s, dann
// InteractiveRead/5 s) verschmelzen zu einem: er uebernimmt die dringendere
// Prioritaet und die spaetere Deadline, behaelt seinen Platz vor dem
// spaeter eingereichten "other" und bedient beide Handler mit einer Antwort.
TEST_CASE("coalescing merges handlers, adopts the more urgent priority and the later deadline")
{
    Harness h(RateBudget{.requests_per_second = 1.0, .burst = 1.0, .max_in_flight = 1});
    h.submit("dp_read", OperationPriority::Polling);   // belegt den Slot
    int calls = 0;
    h.dispatcher.submit({.type = "dp_read", .timeout = 1000ms, .priority = OperationPriority::Polling, .coalesce_key = "k"},
                        [&](auto) { calls++; }, h.now);
    h.dispatcher.submit({.type = "dp_read", .timeout = 5000ms, .priority = OperationPriority::InteractiveRead, .coalesce_key = "k"},
                        [&](auto) { calls++; }, h.now);
    h.submit("dp_read", OperationPriority::InteractiveRead, "other", [&](auto) { calls += 10; });
    CHECK(h.dispatcher.metrics().coalesced == 1);
    CHECK(h.dispatcher.queued() == 2);

    // Die Deadline des Bundles ist die spaetere (5 s): nach 1,5 s lebt es noch.
    h.advance(1500ms);
    CHECK(calls == 0);
    h.answer(1, "dp_report");
    h.advance(0ms);
    REQUIRE(h.sent.size() == 2);
    CHECK(h.sent.back().coalesce_key == "k");   // InteractiveRead vor "other" (gleiche Prio, aber frueher)
    CHECK(h.sent.back().priority == OperationPriority::InteractiveRead);
    h.answer(2, "dp_report");
    CHECK(calls == 2);   // beide Handler mit EINER Antwort
}

// Mit Default-Budget geht der erste Request sofort raus. Ein zweiter mit
// demselben Schluessel wird deshalb nicht angehaengt, sondern als eigener
// Request gesendet (coalesced bleibt 0).
TEST_CASE("coalescing only applies to requests still waiting, never to in-flight ones")
{
    Harness h;
    int calls = 0;
    h.submit("dp_read", OperationPriority::Polling, "k", [&](auto) { calls++; });   // sofort gesendet
    h.submit("dp_read", OperationPriority::Polling, "k", [&](auto) { calls++; });   // neuer Request
    CHECK(h.sent.size() == 2);
    CHECK(h.dispatcher.metrics().coalesced == 0);
}

// 4 Requests/s mit Burst 8: von zwoelf Requests gehen acht sofort raus,
// der Rest im Takt des Nachfuellens (1 Token je 250 ms). Nach einer langen
// Pause fuellt sich der Vorrat nur bis zum Burst, nicht darueber.
TEST_CASE("token bucket: burst, then refill at requests_per_second")
{
    Harness h(RateBudget{.requests_per_second = 4.0, .burst = 8.0, .max_in_flight = 100});
    for (int i = 0; i < 12; i++) h.submit("dp_read", OperationPriority::Polling);
    CHECK(h.sent.size() == 8);
    CHECK(h.dispatcher.queued() == 4);
    CHECK(h.dispatcher.metrics().rate_limit_deferrals >= 1);

    h.advance(250ms);   // +1 Token
    CHECK(h.sent.size() == 9);
    h.advance(500ms);   // +2 Token
    CHECK(h.sent.size() == 11);
    h.advance(3s);      // 12 Token nachgefuellt, aber auf burst (8) gedeckelt
    CHECK(h.sent.size() == 12);
    for (int i = 0; i < 20; i++) h.submit("dp_read", OperationPriority::Polling);
    CHECK(h.sent.size() == 12 + 7);   // 8 Token minus den einen schon verbrauchten
}

// Reichlich Tokens, aber max_in_flight 2: von fuenf Requests sind nur zwei
// gleichzeitig unterwegs; eine Antwort gibt einen Slot fuer den naechsten
// frei. Die Metriken zeigen in_flight, queued und completed passend dazu.
TEST_CASE("max_in_flight caps concurrency independent of tokens")
{
    Harness h(RateBudget{.requests_per_second = 100.0, .burst = 100.0, .max_in_flight = 2});
    for (int i = 0; i < 5; i++) h.submit("dp_read", OperationPriority::Polling);
    CHECK(h.sent.size() == 2);
    CHECK(h.dispatcher.in_flight() == 2);
    h.answer(1, "dp_report");
    h.advance(0ms);
    CHECK(h.sent.size() == 3);
    const auto m = h.dispatcher.metrics();
    CHECK(m.in_flight == 2);
    CHECK(m.queued == 2);
    CHECK(m.completed == 1);
}

// Der erste Request scheitert beim Senden: sein Handler bekommt sofort
// TransportClosed, send_failures zaehlt 1. Der naechste Request wird danach
// normal gesendet und bleibt offen (sein Handler wird nicht gerufen).
TEST_CASE("send failures complete the handler immediately and do not block the queue")
{
    Harness h;
    std::vector<ErrorCode> seen;
    h.send_ok = false;
    h.submit("dp_read", OperationPriority::Polling, "", [&](Result<json> r) { seen.push_back(r.error().code); });
    h.send_ok = true;
    h.submit("dp_read", OperationPriority::Polling, "", [&](Result<json>) { seen.push_back(ErrorCode::Internal); });
    REQUIRE(seen.size() == 1);
    CHECK(seen[0] == ErrorCode::TransportClosed);
    CHECK(h.sent.size() == 1);
    CHECK(h.dispatcher.metrics().send_failures == 1);
}

// Handler setzen im Callback selbst neue Requests ab: einmal aus einer
// Antwort heraus (der dp_write wird direkt gesendet und beantwortet),
// einmal aus einem Timeout heraus (command nach 11 s bei 10 s Default).
// Der neue Request darf dabei weder verloren gehen noch etwas verklemmen.
TEST_CASE("a handler may submit a new request from inside the callback")
{
    Harness h;
    int inner_calls = 0;
    h.submit("dp_read", OperationPriority::Polling, "", [&](Result<json>) {
        h.submit("dp_write", OperationPriority::InteractiveControl, "", [&](Result<json>) { inner_calls++; });
    });
    h.answer(1, "dp_report");
    REQUIRE(h.sent.size() == 2);
    CHECK(h.sent[1].type == "dp_write");
    h.answer(2, "dp_write_result");
    CHECK(inner_calls == 1);

    // Reentrant aus einem Timeout-Handler.
    h.submit("dp_read", OperationPriority::Polling, "", [&](Result<json> r) {
        if (!r) h.submit("command", OperationPriority::SafetyControl);
    });
    h.advance(11s);
    CHECK(h.sent.back().type == "command");
}

// Vier Requests, einer unterwegs und drei wartend: fail_all liefert allen
// den Disconnected-Fehler, zaehlt vier disconnect_failures und leert beide
// Listen. Danach nimmt der Dispatcher wieder Requests an.
TEST_CASE("fail_all completes queued and in-flight requests and counts them")
{
    Harness h(RateBudget{.requests_per_second = 1.0, .burst = 1.0, .max_in_flight = 1});
    int failed = 0;
    for (int i = 0; i < 4; i++) {
        h.submit("dp_read", OperationPriority::Polling, "", [&](Result<json> r) {
            if (!r && r.error().code == ErrorCode::Disconnected) failed++;
        });
    }
    h.dispatcher.fail_all(disconnected_error("x"));
    CHECK(failed == 4);
    CHECK(h.dispatcher.metrics().disconnect_failures == 4);
    CHECK(h.dispatcher.in_flight() == 0);
    CHECK(h.dispatcher.queued() == 0);
    // Danach ist der Dispatcher weiter benutzbar.
    h.advance(1000ms);
    h.submit("dp_read", OperationPriority::Polling);
    CHECK(h.sent.size() == 2);
}

// Praktisch kein Token-Nachschub, Default-Timeout 2 s: ein wartender
// Request, der nie gesendet wird, laeuft genau 2 s nach submit() mit
// RequestTimeout (operation "dp_read") ab, nicht frueher. Die Deadline
// zaehlt also ab dem Einreichen, nicht ab dem Senden.
TEST_CASE("queued requests time out on their submit deadline even if never sent")
{
    Harness h(RateBudget{.requests_per_second = 0.001, .burst = 1.0, .max_in_flight = 1}, 2000ms);
    // Der erste Request belegt den Slot mit langem Budget, damit nur der
    // wartende Request in die Timeout-Metrik faellt.
    h.dispatcher.submit({.type = "dp_read", .timeout = 60000ms, .priority = OperationPriority::Polling}, [](auto) {}, h.now);
    std::optional<Result<json>> outcome;
    h.submit("dp_read", OperationPriority::Polling, "", [&](Result<json> r) { outcome = std::move(r); });
    h.advance(1999ms);
    CHECK_FALSE(outcome.has_value());
    h.advance(2ms);
    REQUIRE(outcome.has_value());
    CHECK(outcome->error().code == ErrorCode::RequestTimeout);
    CHECK(outcome->error().operation == "dp_read");
    CHECK(h.dispatcher.metrics().timeouts == 1);
    CHECK(h.sent.size() == 1);
}

// Setter nach der Konstruktion: mit max_in_flight 1 aus set_budget geht von
// drei Requests nur einer raus, zwei warten. set_default_timeout(100 ms)
// gilt nur fuer danach eingereichte Requests: nach 150 ms laeuft allein der
// vierte ab, die frueheren behalten ihr altes Default-Budget.
TEST_CASE("dispatcher: set_budget and set_default_timeout take effect for later requests")
{
    int sent = 0;
    RequestDispatcher dispatcher([&](const RequestSpec&) -> Result<std::string> {
        return "m-" + std::to_string(++sent);
    });
    const auto t0 = Clock::now();

    dispatcher.set_budget({.requests_per_second = 1.0, .burst = 1.0, .max_in_flight = 1});
    std::vector<Result<json>> results;
    for (int i = 0; i < 3; i++) {
        dispatcher.submit({.type = "dp_read"}, [&](Result<json> r) { results.push_back(std::move(r)); }, t0);
    }
    CHECK(dispatcher.in_flight() == 1);
    CHECK(dispatcher.queued() == 2);
    CHECK(sent == 1);

    dispatcher.set_default_timeout(100ms);
    dispatcher.submit({.type = "dp_read"}, [&](Result<json> r) { results.push_back(std::move(r)); }, t0);
    dispatcher.tick(t0 + 150ms);
    // Nur der Request mit dem neuen 100-ms-Default ist abgelaufen.
    REQUIRE(results.size() == 1);
    CHECK(results.front().error().code == ErrorCode::RequestTimeout);
}

// Bei gesperrtem Senden (set_sending_enabled(false), z. B. waehrend des
// Handshakes) werden Requests nur eingereiht. Nach der Freigabe gehen beide
// raus, das Safety-Kommando vor dem frueher eingereichten Poll.
TEST_CASE("sending disabled queues everything and flushes on enable")
{
    Harness h;
    h.dispatcher.set_sending_enabled(false);
    h.submit("dp_read", OperationPriority::Polling);
    h.submit("command", OperationPriority::SafetyControl);
    CHECK(h.sent.empty());
    CHECK(h.dispatcher.queued() == 2);
    h.dispatcher.set_sending_enabled(true);
    h.advance(0ms);
    REQUIRE(h.sent.size() == 2);
    CHECK(h.sent[0].type == "command");
}

// Die Antwort auf einen bereits abgelaufenen Request wird konsumiert und
// loest genau eine Warnung ueber den Warning-Handler aus. Nachrichten ohne
// oder mit leerem in_reply_to gelten dagegen als spontan (false) und
// erzeugen keine Warnung.
TEST_CASE("late and unknown responses are warned about and consumed")
{
    Harness h(RateBudget{}, 1000ms);
    std::vector<std::string> warnings;
    h.dispatcher.set_warning_handler([&](std::string reason, std::string) { warnings.push_back(reason); });
    h.submit("dp_read", OperationPriority::Polling);
    h.advance(1001ms);   // Timeout
    CHECK(h.dispatcher.on_message({{"type", "dp_report"}, {"in_reply_to", "m-1"}}));   // Nachzuegler
    CHECK(warnings.size() == 1);
    CHECK_FALSE(h.dispatcher.on_message({{"type", "dp_report"}}));   // ohne in_reply_to: spontan
    CHECK(h.dispatcher.on_message({{"type", "dp_report"}, {"in_reply_to", ""}}) == false);
}

// Zwei ota_check-Requests, einer mit ota_none, der andere mit ota_available
// beantwortet: beide enden als Erfolg, unexpected_responses bleibt 0.
TEST_CASE("ota_check accepts either ota_none or ota_available as a response")
{
    Harness h;
    std::optional<Result<json>> a, b;
    h.submit("ota_check", OperationPriority::Background, "", [&](Result<json> r) { a = std::move(r); });
    h.submit("ota_check", OperationPriority::Background, "", [&](Result<json> r) { b = std::move(r); });
    h.answer(1, "ota_none");
    h.answer(2, "ota_available");
    REQUIRE(a.has_value());
    REQUIRE(b.has_value());
    CHECK(a->has_value());
    CHECK(b->has_value());
    CHECK(h.dispatcher.metrics().unexpected_responses == 0);
}

// Regression: Ein wartender, nie gesendeter Request laeuft in der Queue ab,
// und sein Timeout-Handler setzt sofort zwei neue Requests ab. Frueher lief
// der Handler, waehrend tick() noch ueber die Queue iterierte: der
// verschachtelte submit()/tick() sah den abgelaufenen Eintrag erneut
// (doppelt gezaehlter Timeout) und entwertete den Iterator. Erwartet: genau
// ein Timeout, Handler genau einmal, beide Folge-Requests gesendet.
TEST_CASE("a queue timeout handler may submit new requests")
{
    Harness h;
    int timeouts_seen = 0;
    std::optional<Result<nlohmann::json>> follow_up;

    // Senden sperren, damit der Request in der Queue bleibt.
    h.dispatcher.set_sending_enabled(false);
    h.dispatcher.submit(
        {.type = "dp_read", .timeout = 1000ms},
        [&](Result<nlohmann::json> r) {
            REQUIRE_FALSE(r.has_value());
            CHECK(r.error().code == ErrorCode::RequestTimeout);
            ++timeouts_seen;
            h.dispatcher.submit({.type = "dp_read"},
                                [&](Result<nlohmann::json> next) {
                                    follow_up = std::move(next);
                                },
                                h.now);
            h.dispatcher.submit({.type = "log_read"}, [](auto) {}, h.now);
        },
        h.now);
    REQUIRE(h.sent.empty());
    REQUIRE(h.dispatcher.queued() == 1);

    // Freigeben und die Deadline ueberschreiten: der Timeout feuert in
    // tick(), die Folge-Requests gehen aus dem Handler heraus hinaus.
    h.dispatcher.set_sending_enabled(true);
    h.advance(1500ms);

    CHECK(timeouts_seen == 1);
    CHECK(h.dispatcher.metrics().timeouts == 1);
    CHECK(h.dispatcher.queued() == 0);
    CHECK(h.dispatcher.in_flight() == 2);
    REQUIRE(h.sent.size() == 2);
    CHECK(h.sent[0].type == "dp_read");
    CHECK(h.sent[1].type == "log_read");

    // Der Folge-Request ist regulaer offen und wird normal beantwortet.
    CHECK(h.dispatcher.on_message(reply("m-1", "dp_report")));
    REQUIRE(follow_up.has_value());
    CHECK(follow_up->has_value());
}

// Regression: Zwei gesendete Requests laufen im selben tick() ab, und der
// Timeout-Handler des ersten setzt einen neuen Request ab. Frueher
// behandelte der verschachtelte tick() den zweiten Request bereits und
// loeschte den Eintrag, auf den der aeussere Iterator zeigte. Erwartet:
// jeder Handler genau einmal, zwei Timeouts, der neue Request ist gesendet.
TEST_CASE("a pending timeout handler may submit while others expire too")
{
    Harness h;
    int first_calls = 0;
    int second_calls = 0;

    h.dispatcher.submit(
        {.type = "dp_read", .timeout = 1000ms},
        [&](Result<nlohmann::json> r) {
            CHECK_FALSE(r.has_value());
            ++first_calls;
            h.dispatcher.submit({.type = "log_read"}, [](auto) {}, h.now);
        },
        h.now);
    h.dispatcher.submit(
        {.type = "dp_read", .timeout = 1000ms},
        [&](Result<nlohmann::json> r) {
            CHECK_FALSE(r.has_value());
            ++second_calls;
        },
        h.now);
    REQUIRE(h.dispatcher.in_flight() == 2);

    h.advance(1500ms);

    CHECK(first_calls == 1);
    CHECK(second_calls == 1);
    CHECK(h.dispatcher.metrics().timeouts == 2);
    CHECK(h.dispatcher.queued() == 0);
    CHECK(h.dispatcher.in_flight() == 1);
    REQUIRE(h.sent.size() == 3);
    CHECK(h.sent[2].type == "log_read");
}
