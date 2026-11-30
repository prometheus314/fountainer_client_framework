// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// LogService (pagination, timeout retry, Log_Command) and
// CommandService against a fake submit.
#include <catch2/catch_test_macros.hpp>

// Designated initializers with default members are intentional here.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <atomic>
#include <thread>

#include <fountainer/commands.hpp>
#include <fountainer/logs.hpp>

using namespace fountainer;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

// LogService and CommandService on a fake submit that answers nothing
// itself: requests and their handlers are only collected, the test
// answers selectively via answer().
struct Harness {
    DatapointManager manager;
    LogService logs;
    CommandService commands;
    // Submitted requests and, under the same index, their response handlers.
    std::vector<protocol::RequestSpec> requests;
    std::vector<protocol::ResponseHandler> handlers;

    Harness()
    {
        auto submit = [this](protocol::RequestSpec spec,
                             protocol::ResponseHandler handler) {
            requests.push_back(std::move(spec));
            handlers.push_back(std::move(handler));
        };
        auto runner = [](std::function<void()> work) -> Status {
            work();
            return ok();
        };
        manager.bind(submit, runner);
        logs.bind(submit, runner, manager);
        commands.bind(submit, runner);
    }

    // Answers the request with this index.
    void answer(std::size_t index, json message) { handlers.at(index)(std::move(message)); }
};

// log_batch in the firmware's form (boot_id 11).
json log_batch(std::uint32_t first_seq, std::uint32_t count, std::uint32_t next_seq)
{
    json records = json::array();
    for (std::uint32_t i = 0; i < count; i++) {
        records.push_back({{"s", first_seq + i},
                           {"u", 1000 + i},
                           {"ev", 7},
                           {"mod", 2},
                           {"lvl", 3},
                           {"t", "record " + std::to_string(first_seq + i)}});
    }
    return {{"type", "log_batch"}, {"boot_id", 11},   {"first_seq_available", 1},
            {"next_seq", next_seq}, {"dropped_count", 0}, {"overflow", false},
            {"records", records}};
}

// Second setup for the blocking service calls: a submit fake that
// answers every request itself immediately (no worker thread needed).
struct ServiceHarness {
    DatapointManager manager;
    CommandService commands;
    LogService logs;
    std::vector<protocol::RequestSpec> requests;
    // Response to dp_write; tests swap it for a rejection.
    json write_reply = {{"type", "dp_write_result"}, {"status", "applied"}};
    // If set, every request fails immediately with this error.
    std::optional<Error> transport_error;

    // dp_write -> write_reply, command -> always "rejected", log_ack_prev -> ok,
    // everything else -> log_batch with one record (argument list deliberately
    // with a non-number).
    ServiceHarness()
    {
        auto submit = [this](protocol::RequestSpec spec, protocol::ResponseHandler handler) {
            requests.push_back(spec);
            if (transport_error) { handler(fail(*transport_error)); return; }
            if (spec.type == "dp_write") { handler(write_reply); return; }
            if (spec.type == "command") {
                handler(json{{"type", "command_result"}, {"status", "rejected"}, {"error", "not_permitted"}});
                return;
            }
            if (spec.type == "log_ack_prev") { handler(json{{"type", "log_ack_result"}, {"ok", true}}); return; }
            handler(json{{"type", "log_batch"}, {"boot_id", 3}, {"available", true},
                         {"records", json::array({{{"s", 9}, {"a", json::array({1, "x", 2})}, {"t", "hi"}}})}});
        };
        auto runner = [](std::function<void()> work) -> Status { work(); return ok(); };
        manager.bind(submit, runner);
        commands.bind(submit, runner);
        logs.bind(submit, runner, manager);
    }
};


}  // namespace

TEST_CASE("log_read parses the firmware batch shape")
{
    Harness h;
    std::optional<Result<LogBatch>> outcome;
    h.logs.async_read({.since_sequence = 5, .minimum_level = LogLevel::Info,
                       .max_records = 200},
                      [&](Result<LogBatch> r) { outcome = std::move(r); });

    REQUIRE(h.requests.size() == 1);
    CHECK(h.requests[0].type == "log_read");
    CHECK(h.requests[0].body["since_seq"] == 5);
    CHECK(h.requests[0].body["min_level"] == 3);
    CHECK(h.requests[0].body["max_records"] == 128);   // firmware limit

    h.answer(0, log_batch(6, 3, 9));
    REQUIRE(outcome->has_value());
    CHECK((*outcome)->boot_id == 11);
    CHECK((*outcome)->records.size() == 3);
    CHECK((*outcome)->last_sequence() == 8);
}

// Page 1 delivers only 1..40 but reports next_seq 101: the second page must
// start from since_seq 40, otherwise 41..100 would be lost.
TEST_CASE("read_all continues from the last RECEIVED record, not next_seq")
{
    Harness h;

    Result<std::vector<LogRecord>> result{unexpected_t{internal_error("pending")}};
    std::thread worker([&] { result = h.logs.read_all(); });

    while (h.handlers.empty()) std::this_thread::yield();
    // Batch 1: the ring knows up to 100, but the byte budget cut off at 40.
    h.answer(0, log_batch(1, 40, 101));

    while (h.handlers.size() < 2) std::this_thread::yield();
    CHECK(h.requests[1].body["since_seq"] == 40);   // last record, NOT 101
    h.answer(1, log_batch(41, 60, 101));

    worker.join();
    REQUIRE(result.has_value());
    CHECK(result->size() == 100);
    CHECK(result->front().sequence == 1);
    CHECK(result->back().sequence == 100);
}

// Regression: a device that ignores since_seq delivers the same page once
// more; previously read_all then kept asking forever and collected duplicates.
TEST_CASE("read_all fails instead of looping when a page makes no progress")
{
    Harness h;

    Result<std::vector<LogRecord>> result{unexpected_t{internal_error("pending")}};
    std::atomic<bool> done{false};
    std::thread worker([&] {
        result = h.logs.read_all();
        done = true;
    });

    while (h.handlers.empty()) std::this_thread::yield();
    h.answer(0, log_batch(1, 40, 101));

    while (h.handlers.size() < 2) std::this_thread::yield();
    CHECK(h.requests[1].body["since_seq"] == 40);
    h.answer(1, log_batch(1, 40, 101));

    // Either read_all is done now, or it (wrongly) keeps asking.
    while (!done && h.handlers.size() < 3) std::this_thread::yield();
    const bool asked_again = !done;
    // On failure release the worker with an empty batch so that the
    // test fails instead of hanging.
    if (asked_again) h.answer(2, log_batch(101, 0, 101));
    worker.join();

    CHECK_FALSE(asked_again);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().code == ErrorCode::MalformedMessage);
}

// set_state(Off) runs with priority SafetyControl, the others with
// InteractiveControl; state names are case-sensitive.
TEST_CASE("commands map to the wire contract")
{
    Harness h;

    h.commands.async_set_state(FountainState::Off, [](auto) {});
    REQUIRE(h.requests.size() == 1);
    CHECK(h.requests[0].type == "command");
    CHECK(h.requests[0].body["command"] == "set_state");
    CHECK(h.requests[0].body["target_state"] == "Off");
    CHECK(h.requests[0].priority == protocol::OperationPriority::SafetyControl);

    h.commands.async_set_state(FountainState::Auto, [](auto) {});
    CHECK(h.requests[1].priority == protocol::OperationPriority::InteractiveControl);
    CHECK(h.requests[1].body["target_state"] == "Auto");

    // 45 s -> 2 steps of 30 s (rounded up).
    h.commands.async_turn_on_for(45s, [](auto) {});
    CHECK(h.requests[2].body["command"] == "turn_on_duration");
    CHECK(h.requests[2].body["duration_steps"] == 2);

    std::optional<Result<CommandResult>> outcome;
    h.commands.async_reboot([&](Result<CommandResult> r) { outcome = std::move(r); });
    h.answer(3, {{"type", "command_result"}, {"status", "rejected"},
                 {"error", "not_permitted"}});
    REQUIRE(outcome->has_value());
    CHECK_FALSE((*outcome)->applied());
    CHECK((*outcome)->error == "not_permitted");

    h.commands.async_set_state(FountainState::On, [](auto) {});
    CHECK(h.requests.back().body["target_state"] == "On");
    h.commands.async_set_state(FountainState::Manual, [](auto) {});
    CHECK(h.requests.back().body["target_state"] == "Manual");
}

// The duration presets of the user interface are multiples of 30 s.
TEST_CASE("turn_on_for maps the UI presets to exact step counts")
{
    Harness h;
    // 2 / 5 / 10 / 15 min -> 4 / 10 / 20 / 30 steps; an odd 61 s rounds up.
    const std::pair<std::chrono::seconds, int> cases[] = {
        {120s, 4}, {300s, 10}, {600s, 20}, {900s, 30}, {61s, 3},
    };
    std::size_t i = 0;
    for (const auto& [duration, steps] : cases) {
        h.commands.async_turn_on_for(duration, [](auto) {});
        REQUIRE(h.requests.size() == i + 1);
        CHECK(h.requests[i].body["command"] == "turn_on_duration");
        CHECK(h.requests[i].body["duration_steps"] == steps);
        ++i;
    }
}

TEST_CASE("zero duration is rejected client-side")
{
    Harness h;
    std::optional<Result<CommandResult>> outcome;
    h.commands.async_turn_on_for(0s, [&](Result<CommandResult> r) { outcome = std::move(r); });
    REQUIRE(outcome.has_value());
    CHECK(outcome->error().code == ErrorCode::OutOfRange);
    CHECK(h.requests.empty());
}

TEST_CASE("command service: rejected results carry the device error, transport errors propagate")
{
    ServiceHarness h;
    auto rejected = h.commands.restart_pump();
    REQUIRE(rejected.has_value());
    CHECK_FALSE(rejected->applied());
    CHECK(rejected->error == "not_permitted");

    auto reboot = h.commands.reboot();
    REQUIRE(reboot.has_value());
    CHECK(h.requests.back().body["command"] == "reboot");
    CHECK(h.requests.back().priority == protocol::OperationPriority::InteractiveControl);

    std::optional<Result<CommandResult>> async_result;
    h.commands.async_restart_pump([&](Result<CommandResult> r) { async_result = std::move(r); });
    REQUIRE(async_result.has_value());
    CHECK(h.requests.back().body["command"] == "restart");

    h.transport_error = disconnected_error("command");
    auto lost = h.commands.raw("restart", std::nullopt, std::nullopt);
    REQUIRE_FALSE(lost.has_value());
    CHECK(lost.error().code == ErrorCode::Disconnected);

    CommandService unbound;
    CHECK(unbound.reboot().error().code == ErrorCode::Internal);
}

TEST_CASE("log service: batch parsing, ack, Log_Command values and error mapping")
{
    ServiceHarness h;

    auto batch = h.logs.read({.max_records = 500});
    REQUIRE(batch.has_value());
    CHECK(h.requests.back().body["max_records"] == 128);   // firmware upper limit
    CHECK_FALSE(h.requests.back().body.contains("since_seq"));
    CHECK_FALSE(h.requests.back().body.contains("min_level"));
    CHECK(h.requests.back().timeout == 20000ms);
    REQUIRE(batch->records.size() == 1);
    CHECK(batch->records[0].args == std::vector<std::int64_t>{1, 2});   // non-numbers discarded
    CHECK(batch->last_sequence() == 9u);
    CHECK(LogBatch{}.last_sequence() == std::nullopt);

    auto previous = h.logs.read_previous();
    REQUIRE(previous.has_value());
    CHECK(previous->previous_boot_available);
    CHECK(previous->boot_id == 3);
    CHECK(h.requests.back().type == "log_read_prev");

    auto ack = h.logs.ack_previous(3);
    REQUIRE(ack.has_value());
    CHECK(ack->ok);
    CHECK(h.requests.back().body["boot_id"] == 3);

    REQUIRE(h.logs.clear_runtime().has_value());
    CHECK(h.requests.back().body["dp"]["Log_Command"] == 1);
    REQUIRE(h.logs.flush().has_value());
    CHECK(h.requests.back().body["dp"]["Log_Command"] == 3);

    // The device rejects Log_Command: RemoteRejected with the device's reason.
    h.write_reply = {{"type", "dp_write_result"}, {"status", "rejected"}, {"errors", {{"Log_Command", "busy"}}}};
    auto rejected = h.logs.flush();
    REQUIRE_FALSE(rejected.has_value());
    CHECK(rejected.error().code == ErrorCode::RemoteRejected);
    CHECK(rejected.error().remote_detail == "busy");

    // Transport errors reach every call as an error Result.
    h.transport_error = timeout_error("log_read");
    auto timed_out = h.logs.read();
    REQUIRE_FALSE(timed_out.has_value());
    CHECK(timed_out.error().code == ErrorCode::RequestTimeout);
    CHECK_FALSE(h.logs.ack_previous(1).has_value());
    CHECK_FALSE(h.logs.clear_runtime().has_value());

    // Without bind(): Internal error instead of a crash.
    LogService unbound;
    CHECK(unbound.clear_runtime().error().code == ErrorCode::Internal);
    CHECK(unbound.read().error().code == ErrorCode::Internal);
}

// Exactly one retry: the device can briefly hang during a flash log pull.
TEST_CASE("log service: read_all retries a timed-out page exactly once")
{
    DatapointManager manager;
    LogService logs;
    int calls = 0;
    auto submit = [&](protocol::RequestSpec, protocol::ResponseHandler handler) {
        calls++;
        if (calls == 1) { handler(fail(timeout_error("log_read"))); return; }
        handler(json{{"type", "log_batch"}, {"next_seq", 2}, {"records", json::array({{{"s", 1}}})}});
    };
    auto runner = [](std::function<void()> work) -> Status { work(); return ok(); };
    manager.bind(submit, runner);
    logs.bind(submit, runner, manager);

    auto all = logs.read_all();
    REQUIRE(all.has_value());
    CHECK(all->size() == 1);
    CHECK(calls == 2);

    // Two timeouts in a row: give up.
    auto submit_fail = [&](protocol::RequestSpec, protocol::ResponseHandler handler) {
        calls++;
        handler(fail(timeout_error("log_read")));
    };
    LogService failing;
    failing.bind(submit_fail, runner, manager);
    calls = 0;
    auto none = failing.read_all();
    REQUIRE_FALSE(none.has_value());
    CHECK(calls == 2);
}

// Regression: very long on-durations silently overflowed (32 bits) when
// converted into 30 s steps and yielded a short runtime.
TEST_CASE("turn_on_for rejects durations that overflow the step counter")
{
    ServiceHarness h;
    auto result = h.commands.turn_on_for(std::chrono::seconds(std::int64_t{1} << 40));
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().code == ErrorCode::OutOfRange);
    CHECK(h.requests.empty());
}
