// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// RequestDispatcher: Prioritaetsreihenfolge, FIFO je Prioritaet, Coalescing-
// Details, Token-Bucket (Burst, Nachfuellen, Deferrals), max_in_flight,
// Sendefehler, Reentranz aus Handlern, fail_all-Metriken, Queue-Timeouts.
#include <catch2/catch_test_macros.hpp>

// Designated Initializers mit Default-Members sind hier Absicht.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <fountainer/protocol/dispatcher.hpp>

using namespace fountainer;
using namespace fountainer::protocol;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

struct Harness {
    std::vector<RequestSpec> sent;
    bool send_ok = true;
    int counter = 0;
    RequestDispatcher dispatcher;
    TimePoint now = Clock::now();

    explicit Harness(RateBudget budget = {}, std::chrono::milliseconds default_timeout = 10000ms)
        : dispatcher(
              [this](const RequestSpec& spec) -> Result<std::string> {
                  if (!send_ok) return fail(make_error(ErrorDomain::Disconnected, ErrorCode::TransportClosed, "down"));
                  sent.push_back(spec);
                  return "m-" + std::to_string(++counter);
              },
              budget, default_timeout)
    {
    }

    void submit(std::string type, OperationPriority priority, std::string key = {},
                ResponseHandler handler = [](auto) {})
    {
        dispatcher.submit({.type = std::move(type), .priority = priority, .coalesce_key = std::move(key)},
                          std::move(handler), now);
    }
    void answer(int n, const std::string& type)
    {
        dispatcher.on_message({{"type", type}, {"in_reply_to", "m-" + std::to_string(n)}});
    }
    void advance(std::chrono::milliseconds d) { now += d; dispatcher.tick(now); }
};

}  // namespace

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

TEST_CASE("coalescing only applies to requests still waiting, never to in-flight ones")
{
    Harness h;
    int calls = 0;
    h.submit("dp_read", OperationPriority::Polling, "k", [&](auto) { calls++; });   // sofort gesendet
    h.submit("dp_read", OperationPriority::Polling, "k", [&](auto) { calls++; });   // neuer Request
    CHECK(h.sent.size() == 2);
    CHECK(h.dispatcher.metrics().coalesced == 0);
}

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

TEST_CASE("to_string(OperationPriority) names every level")
{
    CHECK(to_string(OperationPriority::SafetyControl) == "safety_control");
    CHECK(to_string(OperationPriority::InteractiveControl) == "interactive_control");
    CHECK(to_string(OperationPriority::InteractiveRead) == "interactive_read");
    CHECK(to_string(OperationPriority::LogTransfer) == "log_transfer");
    CHECK(to_string(OperationPriority::Polling) == "polling");
    CHECK(to_string(OperationPriority::Background) == "background");
}
