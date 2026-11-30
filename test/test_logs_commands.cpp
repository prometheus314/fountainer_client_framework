// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// LogService (inkl. Pagination ueber den letzten empfangenen Record,
// Timeout-Wiederholung, Log_Command) und CommandService gegen einen
// Fake-Submit: Abbildung auf die Wire-Felder, Ablehnungen, Fehlerpfade.
#include <catch2/catch_test_macros.hpp>

// Designated Initializers mit Default-Members sind hier Absicht.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <atomic>
#include <thread>

#include <fountainer/commands.hpp>
#include <fountainer/logs.hpp>

using namespace fountainer;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

// LogService und CommandService an einem Fake-Submit, der nichts selbst
// beantwortet: Requests und ihre Handler werden nur gesammelt, der Test
// antwortet gezielt ueber answer().
struct Harness {
    DatapointManager manager;
    LogService logs;
    CommandService commands;
    // Eingereichte Requests und, unter gleichem Index, ihre Antwort-Handler.
    std::vector<protocol::RequestSpec> requests;
    std::vector<protocol::ResponseHandler> handlers;

    // Bindet die Dienste; der Runner fuehrt die Arbeit direkt im
    // aufrufenden Thread aus.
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

    // Antwortet dem juengsten offenen Request (FIFO ab Index).
    void answer(std::size_t index, json message) { handlers.at(index)(std::move(message)); }
};

// Baut ein log_batch in der Form der Firmware (boot_id 11) mit count
// Records ab Sequenz first_seq und dem angegebenen next_seq des Rings.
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

// Zweiter Aufbau fuer die blockierenden Dienstaufrufe: ein Submit-Fake,
// der jeden Request sofort selbst beantwortet (kein Worker-Thread noetig).
struct ServiceHarness {
    DatapointManager manager;
    CommandService commands;
    LogService logs;
    // Alle eingereichten Requests in Reihenfolge.
    std::vector<protocol::RequestSpec> requests;
    // Antwort auf dp_write; Tests tauschen sie gegen eine Ablehnung aus.
    json write_reply = {{"type", "dp_write_result"}, {"status", "applied"}};
    // Wenn gesetzt, scheitert jeder Request sofort mit diesem Fehler.
    std::optional<Error> transport_error;

    // Bindet alle drei Dienste an einen Submit, der jeden Request sofort
    // beantwortet: dp_write mit write_reply, command immer "rejected",
    // log_ack_prev mit ok, alles andere mit einem log_batch aus einem Record
    // (Argumentliste absichtlich mit einer Nicht-Zahl). Der Runner fuehrt
    // die Arbeit direkt im aufrufenden Thread aus.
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

// async_read mit since_sequence 5, Mindestlevel Info und 200 Records: der
// Request traegt since_seq 5, min_level 3 und das auf 128 gekappte
// max_records. Die Antwort wird zum LogBatch (boot_id, drei Records,
// letzte Sequenz 8).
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
    CHECK(h.requests[0].body["max_records"] == 128);   // Firmware-Grenze

    h.answer(0, log_batch(6, 3, 9));
    REQUIRE(outcome->has_value());
    CHECK((*outcome)->boot_id == 11);
    CHECK((*outcome)->records.size() == 3);
    CHECK((*outcome)->last_sequence() == 8);
}

// read_all blockiert in einem Worker-Thread, der Test beantwortet die
// Seiten: Seite 1 liefert nur die Records 1..40, meldet aber next_seq 101.
// Die zweite Seite muss ab since_seq 40 angefordert werden, sonst gingen
// 41..100 verloren. Erwartet: alle 100 Records lueckenlos von 1 bis 100.
TEST_CASE("read_all continues from the last RECEIVED record, not next_seq")
{
    Harness h;

    Result<std::vector<LogRecord>> result{unexpected_t{internal_error("pending")}};
    std::thread worker([&] { result = h.logs.read_all(); });

    while (h.handlers.empty()) std::this_thread::yield();
    // Batch 1: Ring kennt bis 100, Byte-Budget hat aber bei 40 gekappt.
    h.answer(0, log_batch(1, 40, 101));

    while (h.handlers.size() < 2) std::this_thread::yield();
    CHECK(h.requests[1].body["since_seq"] == 40);   // letzter Record, NICHT 101
    h.answer(1, log_batch(41, 60, 101));

    worker.join();
    REQUIRE(result.has_value());
    CHECK(result->size() == 100);
    CHECK(result->front().sequence == 1);
    CHECK(result->back().sequence == 100);
}

// Regression: Ein Geraet, das since_seq ignoriert, liefert auf die zweite
// Anfrage wieder dieselbe Seite (Records 1..40, next_seq 101). Frueher
// fragte read_all dann endlos weiter und sammelte Duplikate. Erwartet: kein
// dritter Request, read_all endet mit MalformedMessage.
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
    // Geraet ignoriert since_seq: dieselbe Seite noch einmal.
    h.answer(1, log_batch(1, 40, 101));

    // Entweder ist read_all jetzt fertig, oder es fragt (fehlerhaft) weiter.
    while (!done && h.handlers.size() < 3) std::this_thread::yield();
    const bool asked_again = !done;
    // Im Fehlerfall den Worker mit einem leeren Batch erloesen, damit der
    // Test scheitert statt zu haengen.
    if (asked_again) h.answer(2, log_batch(101, 0, 101));
    worker.join();

    CHECK_FALSE(asked_again);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().code == ErrorCode::MalformedMessage);
}

// Abbildung der Kommandos auf command-Requests: set_state(Off) traegt
// target_state "Off" mit Prioritaet SafetyControl, set_state(Auto) nur
// InteractiveControl; jeder FountainState geht mit seinem exakten,
// case-sensitiven Namen als target_state hinaus. turn_on_for(45 s) wird zu
// zwei 30-s-Schritten. Ein
// vom Geraet abgelehnter reboot ist ein Erfolg-Result mit applied() ==
// false und dem Geraetefehler.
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

    // 45 s -> 2 Schritte a 30 s (aufgerundet).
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

    // Die uebrigen Zustandsnamen auf der Leitung.
    h.commands.async_set_state(FountainState::On, [](auto) {});
    CHECK(h.requests.back().body["target_state"] == "On");
    h.commands.async_set_state(FountainState::Manual, [](auto) {});
    CHECK(h.requests.back().body["target_state"] == "Manual");
}

// Die Dauer-Voreinstellungen der Bedienoberflaeche sind Vielfache von 30 s
// und muessen exakt die erwarteten duration_steps ergeben; eine krumme
// Dauer wird auf den naechsten ganzen Schritt aufgerundet.
TEST_CASE("turn_on_for maps the UI presets to exact step counts")
{
    Harness h;
    // 2 / 5 / 10 / 15 min -> 4 / 10 / 20 / 30 Schritte; krumme 61 s runden auf.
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

// turn_on_for(0 s) scheitert sofort im Client mit OutOfRange; es wird kein
// Request an das Geraet eingereicht.
TEST_CASE("zero duration is rejected client-side")
{
    Harness h;
    std::optional<Result<CommandResult>> outcome;
    h.commands.async_turn_on_for(0s, [&](Result<CommandResult> r) { outcome = std::move(r); });
    REQUIRE(outcome.has_value());
    CHECK(outcome->error().code == ErrorCode::OutOfRange);
    CHECK(h.requests.empty());
}

// CommandService gegen den ServiceHarness: ein vom Geraet abgelehntes
// Kommando ist ein Erfolg-Result mit applied() == false und dem
// Geraetefehler; reboot/restart_pump senden "reboot"/"restart" (reboot mit
// InteractiveControl). Ein Transportfehler kommt als Fehler-Result an, ein
// ungebundener Service meldet Internal.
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

// LogService gegen den ServiceHarness: read kappt max_records auf 128,
// laesst since_seq/min_level bei Default-Optionen weg und setzt 20 s
// Timeout; Nicht-Zahlen in den Record-Argumenten werden verworfen. Dazu
// read_previous (log_read_prev, Feld "available" und boot_id), ack_previous, die Log_Command-Werte (clear_runtime = 1,
// flush = 3) sowie Ablehnung, Transportfehler und ungebundener Service.
TEST_CASE("log service: batch parsing, ack, Log_Command values and error mapping")
{
    ServiceHarness h;

    auto batch = h.logs.read({.max_records = 500});
    REQUIRE(batch.has_value());
    CHECK(h.requests.back().body["max_records"] == 128);   // Firmware-Obergrenze
    CHECK_FALSE(h.requests.back().body.contains("since_seq"));
    CHECK_FALSE(h.requests.back().body.contains("min_level"));
    CHECK(h.requests.back().timeout == 20000ms);
    REQUIRE(batch->records.size() == 1);
    CHECK(batch->records[0].args == std::vector<std::int64_t>{1, 2});   // Nicht-Zahlen verworfen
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

    // Geraet lehnt Log_Command ab: RemoteRejected mit dem Grund des Geraets.
    h.write_reply = {{"type", "dp_write_result"}, {"status", "rejected"}, {"errors", {{"Log_Command", "busy"}}}};
    auto rejected = h.logs.flush();
    REQUIRE_FALSE(rejected.has_value());
    CHECK(rejected.error().code == ErrorCode::RemoteRejected);
    CHECK(rejected.error().remote_detail == "busy");

    // Transportfehler erreichen jeden Aufruf als Fehler-Result.
    h.transport_error = timeout_error("log_read");
    auto timed_out = h.logs.read();
    REQUIRE_FALSE(timed_out.has_value());
    CHECK(timed_out.error().code == ErrorCode::RequestTimeout);
    CHECK_FALSE(h.logs.ack_previous(1).has_value());
    CHECK_FALSE(h.logs.clear_runtime().has_value());

    // Ohne bind(): Internal-Fehler statt Absturz.
    LogService unbound;
    CHECK(unbound.clear_runtime().error().code == ErrorCode::Internal);
    CHECK(unbound.read().error().code == ErrorCode::Internal);
}

// read_all bei Timeouts: scheitert eine Seite einmal mit RequestTimeout,
// wird sie wiederholt und das Ergebnis geliefert (2 Aufrufe). Scheitert
// auch die Wiederholung, gibt read_all nach genau zwei Versuchen mit dem
// Fehler auf (das Geraet kann bei einem Flash-Log-Pull kurz haengen).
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

    // Zwei Timeouts hintereinander: aufgeben.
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

// Regression: Sehr lange Einschaltdauern liefen beim Umrechnen in
// 30-s-Schritte still ueber (32 Bit) und ergaben eine kurze Laufzeit.
// Erwartet: OutOfRange, es geht kein Kommando ans Geraet.
TEST_CASE("turn_on_for rejects durations that overflow the step counter")
{
    ServiceHarness h;
    auto result = h.commands.turn_on_for(std::chrono::seconds(std::int64_t{1} << 40));
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().code == ErrorCode::OutOfRange);
    CHECK(h.requests.empty());
}
