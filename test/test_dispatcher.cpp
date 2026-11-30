// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// RequestDispatcher with a fake send function and fake clock: correlation,
// deadlines, priorities, coalescing, token bucket, reentrancy from handlers.
#include <catch2/catch_test_macros.hpp>

// Designated initializers with default members are intentional here.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <fountainer/protocol/dispatcher.hpp>
#include <fountainer/protocol/fountain_messages.hpp>

using namespace fountainer;
using namespace fountainer::protocol;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

json reply(const std::string& msg_id, const std::string& type)
{
    return {{"type", type}, {"in_reply_to", msg_id}};
}

// Dispatcher with a fake send function and a manually set clock: sent
// requests end up in sent and get the msg_ids "m-1", "m-2", ...
struct Harness {
    std::vector<RequestSpec> sent;
    // false: the send function reports a closed transport.
    bool send_ok = true;
    int counter = 0;
    RequestDispatcher dispatcher;
    // Fake time; only advances via advance().
    TimePoint now = Clock::now();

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

    // Request without a body with the default timeout; key is the optional coalesce_key.
    void submit(std::string type, OperationPriority priority, std::string key = {},
                ResponseHandler handler = [](auto) {})
    {
        dispatcher.submit({.type = std::move(type), .priority = priority,
                           .coalesce_key = std::move(key)},
                          std::move(handler), now);
    }

    // Response to the n-th sent request (msg_id "m-n").
    void answer(int n, const std::string& type)
    {
        dispatcher.on_message(reply("m-" + std::to_string(n), type));
    }

    // Advances the fake clock and calls tick().
    void advance(std::chrono::milliseconds delta)
    {
        now += delta;
        dispatcher.tick(now);
    }
};

}  // namespace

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

// The message counts as consumed; the request fails so that wrongly
// correlated responses are not processed further unnoticed.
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
    REQUIRE(fast.has_value());        // only the short request expired
    CHECK_FALSE(fast->has_value());
    CHECK(fast->error().code == ErrorCode::RequestTimeout);
    CHECK_FALSE(slow.has_value());

    h.advance(4000ms);
    REQUIRE(slow.has_value());
    CHECK(slow->error().code == ErrorCode::RequestTimeout);
}

// One token per second, one slot: the first poll occupies it, the rest waits
// in deliberately mixed order.
TEST_CASE("strict priority: a safety command overtakes everything waiting")
{
    Harness h(RateBudget{.requests_per_second = 1.0, .burst = 1.0, .max_in_flight = 1});
    h.submit("dp_read", OperationPriority::Polling);               // goes out immediately (1 token)
    h.submit("dp_read", OperationPriority::Background);
    h.submit("log_read", OperationPriority::LogTransfer);
    h.submit("dp_read", OperationPriority::InteractiveRead);
    h.submit("command", OperationPriority::SafetyControl);
    h.submit("dp_write", OperationPriority::InteractiveControl);
    REQUIRE(h.sent.size() == 1);
    CHECK(h.dispatcher.queued() == 5);

    // Response frees the slot + 1 token per second: order by urgency.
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
    h.submit("dp_read", OperationPriority::Polling);   // occupies the slot
    int calls = 0;
    h.dispatcher.submit({.type = "dp_read", .timeout = 1000ms, .priority = OperationPriority::Polling, .coalesce_key = "k"},
                        [&](auto) { calls++; }, h.now);
    h.dispatcher.submit({.type = "dp_read", .timeout = 5000ms, .priority = OperationPriority::InteractiveRead, .coalesce_key = "k"},
                        [&](auto) { calls++; }, h.now);
    h.submit("dp_read", OperationPriority::InteractiveRead, "other", [&](auto) { calls += 10; });
    CHECK(h.dispatcher.metrics().coalesced == 1);
    CHECK(h.dispatcher.queued() == 2);

    // The bundle's deadline is the later one (5 s): after 1.5 s it is still alive.
    h.advance(1500ms);
    CHECK(calls == 0);
    h.answer(1, "dp_report");
    h.advance(0ms);
    REQUIRE(h.sent.size() == 2);
    CHECK(h.sent.back().coalesce_key == "k");   // InteractiveRead before "other" (same prio, but earlier)
    CHECK(h.sent.back().priority == OperationPriority::InteractiveRead);
    h.answer(2, "dp_report");
    CHECK(calls == 2);   // both handlers with ONE response
}

TEST_CASE("coalescing only applies to requests still waiting, never to in-flight ones")
{
    Harness h;
    int calls = 0;
    h.submit("dp_read", OperationPriority::Polling, "k", [&](auto) { calls++; });   // sent at once
    h.submit("dp_read", OperationPriority::Polling, "k", [&](auto) { calls++; });   // new request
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

    h.advance(250ms);   // +1 token
    CHECK(h.sent.size() == 9);
    h.advance(500ms);   // +2 tokens
    CHECK(h.sent.size() == 11);
    h.advance(3s);      // 12 tokens refilled, but capped at burst (8)
    CHECK(h.sent.size() == 12);
    for (int i = 0; i < 20; i++) h.submit("dp_read", OperationPriority::Polling);
    CHECK(h.sent.size() == 12 + 7);   // 8 tokens minus the one already consumed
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

    // Reentrant from a timeout handler.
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
    // The dispatcher remains usable afterwards.
    h.advance(1000ms);
    h.submit("dp_read", OperationPriority::Polling);
    CHECK(h.sent.size() == 2);
}

// The deadline counts from submission, not from sending.
TEST_CASE("queued requests time out on their submit deadline even if never sent")
{
    Harness h(RateBudget{.requests_per_second = 0.001, .burst = 1.0, .max_in_flight = 1}, 2000ms);
    // The first request occupies the slot with a long budget so that only
    // the waiting request falls into the timeout metric.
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

// set_default_timeout only applies to requests submitted afterwards.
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
    // Only the request with the new 100 ms default has expired.
    REQUIRE(results.size() == 1);
    CHECK(results.front().error().code == ErrorCode::RequestTimeout);
}

// Sending is blocked e.g. during the handshake.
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

// Messages without or with an empty in_reply_to count as unsolicited (false, no warning).
TEST_CASE("late and unknown responses are warned about and consumed")
{
    Harness h(RateBudget{}, 1000ms);
    std::vector<std::string> warnings;
    h.dispatcher.set_warning_handler([&](std::string reason, std::string) { warnings.push_back(reason); });
    h.submit("dp_read", OperationPriority::Polling);
    h.advance(1001ms);   // Timeout
    CHECK(h.dispatcher.on_message({{"type", "dp_report"}, {"in_reply_to", "m-1"}}));   // straggler
    CHECK(warnings.size() == 1);
    CHECK_FALSE(h.dispatcher.on_message({{"type", "dp_report"}}));   // no in_reply_to: unsolicited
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

// Regression: the timeout handler of a waiting request ran while tick()
// was still iterating over the queue: the nested submit()/tick() saw the
// expired entry again (timeout counted twice) and invalidated the
// iterator.
TEST_CASE("a queue timeout handler may submit new requests")
{
    Harness h;
    int timeouts_seen = 0;
    std::optional<Result<nlohmann::json>> follow_up;

    // Block sending so that the request stays in the queue.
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

    // Unblock and exceed the deadline.
    h.dispatcher.set_sending_enabled(true);
    h.advance(1500ms);

    CHECK(timeouts_seen == 1);
    CHECK(h.dispatcher.metrics().timeouts == 1);
    CHECK(h.dispatcher.queued() == 0);
    CHECK(h.dispatcher.in_flight() == 2);
    REQUIRE(h.sent.size() == 2);
    CHECK(h.sent[0].type == "dp_read");
    CHECK(h.sent[1].type == "log_read");

    CHECK(h.dispatcher.on_message(reply("m-1", "dp_report")));
    REQUIRE(follow_up.has_value());
    CHECK(follow_up->has_value());
}

// Regression: two sent requests expire in the same tick(), the handler of
// the first submits a new one. Previously the nested tick() already handled
// the second and erased the entry under the outer iterator.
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
