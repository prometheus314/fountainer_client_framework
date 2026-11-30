// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Datapoint API beyond the typed standard paths: descriptor helpers,
// snapshot, WriteSet, manager methods by name and poller control.
#include <catch2/catch_test_macros.hpp>

// Designated initializers with default members are intentional here.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <set>

#include <fountainer/datapoints/catalog.hpp>
#include <fountainer/datapoints/manager.hpp>
#include <fountainer/datapoints/poller.hpp>
#include <fountainer/datapoints/write_set.hpp>

using namespace fountainer;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

// Manager with a synchronous fake submit: dp_read answers from `device`, dp_write
// writes into it ("applied" with readback). With auto_answer=false the
// response is withheld and the handler is parked in `handlers`.
struct Harness {
    DatapointManager manager;
    std::vector<protocol::RequestSpec> requests;
    std::vector<protocol::ResponseHandler> handlers;
    bool auto_answer = true;
    json device = json::object();

    Harness()
    {
        manager.bind(
            [this](protocol::RequestSpec spec, protocol::ResponseHandler handler) {
                requests.push_back(spec);
                if (!auto_answer) {
                    handlers.push_back(std::move(handler));
                    return;
                }
                if (spec.type == "dp_read") {
                    json dp = json::object();
                    for (const auto& n : spec.body["names"])
                        if (device.contains(n.get<std::string>())) dp[n.get<std::string>()] = device[n.get<std::string>()];
                    handler(json{{"type", "dp_report"}, {"dp", dp}});
                } else {
                    for (const auto& [k, v] : spec.body["dp"].items()) device[k] = v;
                    handler(json{{"type", "dp_write_result"}, {"status", "applied"}, {"readback", spec.body["dp"]}});
                }
            },
            [](std::function<void()> work) -> Status {
                work();
                return ok();
            });
    }
};

}  // namespace

TEST_CASE("descriptor helpers: writable, readable, numeric; typed constant -> descriptor")
{
    const auto& pressure = dp::Fon_Current_Pressure.descriptor();
    CHECK(pressure.name == "Fon_Current_Pressure");
    CHECK(pressure.readable());
    CHECK_FALSE(pressure.writable());
    CHECK(pressure.numeric());

    CHECK(dp::Fon_Min_Pressure.descriptor().writable());
    CHECK_FALSE(dp::Device_Serial_Number.descriptor().numeric());   // U64 as a hex string
    CHECK_FALSE(catalog::at(dp::Network_SSID).numeric());            // STR

    DatapointDescriptor write_only = pressure;
    write_only.access = Access::WriteOnly;
    CHECK(write_only.writable());
    CHECK_FALSE(write_only.readable());

    // Every type constant points to its own catalog entry.
    CHECK(&dp::System_Uptime.descriptor() == &catalog::at(dp::System_Uptime));
    CHECK(&catalog::at(DatapointId::System_Uptime) == &catalog::at(dp::System_Uptime));
}

TEST_CASE("DatapointSnapshot stores values, unknown names and typed access")
{
    DatapointSnapshot snapshot;
    CHECK(snapshot.empty());
    CHECK(snapshot.size() == 0);

    snapshot.set("System_Uptime", std::uint32_t{5});
    snapshot.set("System_Uptime", std::uint32_t{6});   // overwrites
    snapshot.set("Fon_Current_Pressure", 1.5f);
    snapshot.add_unknown("Future_Point");

    CHECK_FALSE(snapshot.empty());
    CHECK(snapshot.size() == 2);
    CHECK(snapshot.contains("System_Uptime"));
    CHECK_FALSE(snapshot.contains("Fon_Min_Pressure"));
    REQUIRE(snapshot.find("System_Uptime") != nullptr);
    CHECK(std::get<std::uint32_t>(*snapshot.find("System_Uptime")) == 6u);
    CHECK(snapshot.find("nope") == nullptr);
    CHECK(snapshot.unknown() == std::vector<std::string>{"Future_Point"});
    CHECK(snapshot.values().size() == 2);

    auto uptime = snapshot.get(dp::System_Uptime);
    REQUIRE(uptime.has_value());
    CHECK(*uptime == 6u);
    auto missing = snapshot.get(dp::Fon_Min_Pressure);
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().code == ErrorCode::UnknownDatapoint);
    CHECK(missing.error().datapoint == "Fon_Min_Pressure");

    // Wrong variant -> TypeMismatch instead of an exception.
    snapshot.set("Fon_Min_Pressure", std::uint8_t{1});
    auto wrong = snapshot.get(dp::Fon_Min_Pressure);
    REQUIRE_FALSE(wrong.has_value());
    CHECK(wrong.error().code == ErrorCode::TypeMismatch);
}

// The value range is only checked in validate(), not already in set().
TEST_CASE("DatapointWriteSet: bookkeeping, access/type checks on set, range check on validate")
{
    DatapointWriteSet set;
    CHECK(set.empty());
    set.set(dp::Fon_Min_Pressure, 1.0f).set(dp::Fon_Min_Pressure, 1.5f);   // chainable, overwrites
    REQUIRE(set.set("Fon_Max_Pressure", DatapointValue{3.0f}).has_value());
    CHECK(set.size() == 2);
    CHECK(std::get<float>(set.values().at("Fon_Min_Pressure")) == 1.5f);
    CHECK(set.validate().has_value());

    auto unknown = set.set("Nope", DatapointValue{1.0f});
    CHECK(unknown.error().code == ErrorCode::UnknownDatapoint);
    CHECK_FALSE(set.set("Fon_Current_Pressure", DatapointValue{1.0f}));         // RO
    CHECK_FALSE(set.set("Fon_Min_Pressure", DatapointValue{std::string("x")})); // type
    CHECK(set.size() == 2);
    CHECK(std::get<float>(set.values().at("Fon_Min_Pressure")) == 1.5f);

    set.set(dp::Fon_Min_Pressure, 99.0f);   // outside 0..10
    CHECK_FALSE(set.validate().has_value());

    set.clear();
    CHECK(set.empty());
    // An empty batch is not a valid write job.
    CHECK(set.validate().error().code == ErrorCode::EmptySelection);
}

TEST_CASE("manager: dynamic read/write by name and read_names")
{
    Harness h;
    h.device["System_Uptime"] = 77;
    h.device["Fon_Min_Pressure"] = 1.25;

    auto uptime = h.manager.read("System_Uptime");
    REQUIRE(uptime.has_value());
    CHECK(std::get<std::uint32_t>(*uptime) == 77u);

    auto unknown = h.manager.read("No_Such_Point");
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().code == ErrorCode::UnknownDatapoint);
    CHECK(h.requests.size() == 1);   // an unknown name does not go to the network

    // The device does not deliver the datapoint -> UnknownDatapoint with the name.
    auto silent = h.manager.read("System_RSSI");
    REQUIRE_FALSE(silent.has_value());
    CHECK(silent.error().datapoint == "System_RSSI");

    auto both = h.manager.read_names({"System_Uptime", "Fon_Min_Pressure"});
    REQUIRE(both.has_value());
    CHECK(both->size() == 2);
    CHECK(h.requests.back().body["names"].size() == 2);

    auto written = h.manager.write("Fon_Min_Pressure", DatapointValue{1.75f});
    REQUIRE(written.has_value());
    CHECK(written->applied());
    CHECK(h.device["Fon_Min_Pressure"] == 1.75);

    auto read_only = h.manager.write("System_Uptime", DatapointValue{std::uint32_t{1}});
    REQUIRE_FALSE(read_only.has_value());
    CHECK(read_only.error().code == ErrorCode::ReadOnlyDatapoint);

    auto wrong_type = h.manager.write("Fon_Min_Pressure", DatapointValue{std::uint8_t{1}});
    REQUIRE_FALSE(wrong_type.has_value());
    CHECK(wrong_type.error().code == ErrorCode::TypeMismatch);
}

// mark_all_stale() is called on connection loss: the value stays
// displayable (concept §21.3).
TEST_CASE("manager: cached_raw, cached_snapshot and typed cached() only see received values")
{
    Harness h;
    CHECK_FALSE(h.manager.cached_raw("System_Uptime").has_value());
    CHECK(h.manager.cached_snapshot().empty());
    CHECK_FALSE(h.manager.cached(dp::System_Uptime).has_value());

    h.manager.ingest_report(json{{"System_Uptime", 12}, {"Fon_Current_Pressure", 2.5}},
                            DatapointSource::UnsolicitedReport, 9u);

    auto raw = h.manager.cached_raw("System_Uptime");
    REQUIRE(raw.has_value());
    CHECK(std::get<std::uint32_t>(raw->value) == 12u);
    CHECK(raw->quality == DataQuality::Good);
    CHECK(raw->source == DatapointSource::UnsolicitedReport);
    CHECK(raw->report_sequence == 9u);

    auto typed = h.manager.cached(dp::Fon_Current_Pressure);
    REQUIRE(typed.has_value());
    CHECK(typed->value == 2.5f);

    const auto snapshot = h.manager.cached_snapshot();
    CHECK(snapshot.size() == 2);
    CHECK(snapshot.contains("Fon_Current_Pressure"));
    CHECK(h.requests.empty());   // cache accesses never go to the network

    h.manager.mark_all_stale();
    CHECK(h.manager.cached_raw("System_Uptime")->quality == DataQuality::Stale);
    CHECK(h.manager.cached_snapshot().size() == 2);   // values are preserved
    auto stale = h.manager.cached(dp::Fon_Current_Pressure);
    REQUIRE(stale.has_value());
    CHECK(stale->quality == DataQuality::Stale);
    CHECK(stale->value == 2.5f);
}

TEST_CASE("manager: stage by name validates name, access and type")
{
    Harness h;
    // Rejected entries: unknown, read-only, wrong type.
    CHECK(h.manager.stage("Nope", DatapointValue{1.0f}).error().code == ErrorCode::UnknownDatapoint);
    CHECK(h.manager.stage("System_Uptime", DatapointValue{std::uint32_t{1}}).error().code ==
          ErrorCode::ReadOnlyDatapoint);
    CHECK(h.manager.stage("Fon_Min_Pressure", DatapointValue{std::uint8_t{1}}).error().code ==
          ErrorCode::TypeMismatch);
    CHECK_FALSE(h.manager.has_staged_changes());

    REQUIRE(h.manager.stage("Fon_Min_Pressure", DatapointValue{2.0f}).has_value());
    REQUIRE(h.manager.stage(dp::Fon_Max_Pressure, 4.0f).has_value());
    CHECK(h.manager.has_staged_changes());
    auto committed = h.manager.commit();
    REQUIRE(committed.has_value());
    CHECK(h.requests.back().body["dp"].size() == 2);
    CHECK_FALSE(h.manager.has_staged_changes());

    auto nothing = h.manager.commit();
    REQUIRE_FALSE(nothing.has_value());
    CHECK(nothing.error().code == ErrorCode::EmptySelection);
}

TEST_CASE("manager: validate_constraints checks planned changes against the cache")
{
    Harness h;
    // Pre-fill the cache with a valid pressure chain (0.5 < 1.0 < 3.0 < 5.0).
    h.manager.ingest_report(json{{"Fon_Alert_Low_Pressure", 0.5}, {"Fon_Min_Pressure", 1.0},
                                 {"Fon_Max_Pressure", 3.0}, {"Fon_Alert_High_Pressure", 5.0}},
                            DatapointSource::ExplicitRead, std::nullopt);

    DatapointWriteSet fine;
    fine.set(dp::Fon_Min_Pressure, 2.0f);
    CHECK(h.manager.validate_constraints(fine).has_value());

    DatapointWriteSet crossing;
    crossing.set(dp::Fon_Min_Pressure, 3.5f);   // above the cached Max
    auto violated = h.manager.validate_constraints(crossing);
    REQUIRE_FALSE(violated.has_value());
    CHECK(violated.error().code == ErrorCode::ConstraintViolation);

    // Both sides shifted at once: consistent again.
    crossing.set(dp::Fon_Max_Pressure, 4.0f);
    CHECK(h.manager.validate_constraints(crossing).has_value());
    CHECK(h.requests.empty());
}

TEST_CASE("manager: subscribe_raw filters by name, subscribe_all sees everything")
{
    Harness h;
    std::vector<std::string> named, all;
    auto one = h.manager.subscribe_raw("System_Uptime", [&](const AnyDatapointChange& c) {
        named.emplace_back(c.descriptor->name);
    });
    auto every = h.manager.subscribe_all([&](const AnyDatapointChange& c) { all.emplace_back(c.descriptor->name); });

    h.manager.ingest_report(json{{"System_Uptime", 1}, {"System_RSSI", -60}}, DatapointSource::PeriodicPoll,
                            std::nullopt);
    // An unchanged value triggers no notification.
    h.manager.ingest_report(json{{"System_Uptime", 1}}, DatapointSource::PeriodicPoll, std::nullopt);

    CHECK(named == std::vector<std::string>{"System_Uptime"});
    CHECK(all.size() == 2);

    one.reset();
    h.manager.ingest_report(json{{"System_Uptime", 2}}, DatapointSource::PeriodicPoll, std::nullopt);
    CHECK(named.size() == 1);
    CHECK(all.size() == 3);
}

TEST_CASE("manager: ingest_report returns the decoded snapshot and collects unknown names")
{
    Harness h;
    const auto snapshot = h.manager.ingest_report(
        json{{"System_Uptime", 3}, {"Future_Point", 1}, {"Fon_Current_State", "wrong-type"}},
        DatapointSource::UnsolicitedReport, std::nullopt);
    CHECK(snapshot.contains("System_Uptime"));
    CHECK(snapshot.unknown().size() == 2);
    CHECK_FALSE(h.manager.cached_raw("Fon_Current_State").has_value());
}

TEST_CASE("poller: every() by name is all-or-nothing")
{
    Harness h;
    h.auto_answer = false;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(0s);

    auto bad = poller.every(1s, std::vector<std::string>{"System_Uptime", "Nope"});
    REQUIRE_FALSE(bad.has_value());
    CHECK(bad.error().code == ErrorCode::UnknownDatapoint);

    REQUIRE(poller.every(1s, std::vector<std::string>{"System_RSSI"}).has_value());
    poller.start();
    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    REQUIRE(h.requests.size() == 1);
    // The failed call did not enter anything (not even System_Uptime).
    std::set<std::string> names;
    for (const auto& n : h.requests[0].body["names"]) names.insert(n.get<std::string>());
    CHECK(names == std::set<std::string>{"System_RSSI"});
}

TEST_CASE("poller: pause/resume/stop control running() and ticks")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(0s);
    poller.every(1s, dp::System_Uptime);
    CHECK_FALSE(poller.running());

    poller.start();
    CHECK(poller.running());
    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    CHECK(h.requests.size() == 1);

    // Paused: no request despite the elapsed interval.
    poller.pause();
    CHECK_FALSE(poller.running());
    poller.tick(t0 + 5s, t0);
    CHECK(h.requests.size() == 1);

    // resume() sets the grid up anew: due immediately.
    poller.resume();
    CHECK(poller.running());
    poller.tick(t0 + 5500ms, t0);
    CHECK(h.requests.size() == 2);

    poller.stop();
    CHECK_FALSE(poller.running());
    poller.tick(t0 + 10s, t0);
    CHECK(h.requests.size() == 2);
}

TEST_CASE("poller: disable() removes datapoints from the schedule")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(0s);
    poller.every(1s, dp::System_Uptime, dp::System_RSSI);
    poller.disable(dp::System_RSSI);
    poller.start();
    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    REQUIRE(h.requests.size() == 1);
    CHECK(h.requests[0].body["names"] == json::array({"System_Uptime"}));
}

// The other classes have longer intervals than the 250 ms for realtime.
TEST_CASE("poller: set_class_interval changes the intervals used by start_defaults")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(0s);
    poller.set_class_interval(PollClass::Realtime, 250ms);
    poller.start_defaults();

    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    const auto first = h.requests.size();
    REQUIRE(first >= 1);

    poller.tick(t0 + 250ms, t0);
    REQUIRE(h.requests.size() == first + 1);
    for (const auto& n : h.requests.back().body["names"])
        CHECK(catalog::find(n.get<std::string>())->poll_class == PollClass::Realtime);
}

TEST_CASE("poller: next_deadline reports the next due time")
{
    Harness h;
    h.auto_answer = true;
    DatapointPoller poller(h.manager);
    const auto t0 = DatapointPoller::Clock::now();
    CHECK(poller.next_deadline(t0) == DatapointPoller::TimePoint::max());   // not started

    poller.set_keepalive(0s);
    poller.every(2s, dp::System_Uptime);
    poller.start();
    CHECK(poller.next_deadline(t0) == t0);   // grid not yet set up -> immediately

    poller.tick(t0, t0);
    CHECK(poller.next_deadline(t0) == t0 + 2s);

    poller.pause();
    CHECK(poller.next_deadline(t0) == DatapointPoller::TimePoint::max());
}

// An interval of 0 ms must not make the grid advance divide by zero.
TEST_CASE("poller: a zero interval polls on every tick instead of crashing")
{
    Harness h;
    DatapointPoller poller(h.manager);
    poller.set_keepalive(0s);
    poller.every(0ms, dp::System_Uptime);
    poller.start();
    const auto t0 = DatapointPoller::Clock::now();
    poller.tick(t0, t0);
    poller.tick(t0 + 100ms, t0);
    poller.tick(t0 + 200ms, t0);
    CHECK(h.requests.size() == 3);
}
