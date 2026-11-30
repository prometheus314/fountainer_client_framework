// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// DatapointRestoreGuard against a fake submit that answers synchronously:
// baseline capture, restore (explicit, destructor, move), dismiss, errors.
#include <catch2/catch_test_macros.hpp>

#include <fountainer/datapoints/restore_guard.hpp>

using namespace fountainer;
using nlohmann::json;

namespace {

// Answers every request immediately so that the synchronous manager calls
// run with an inline runner without a second thread. `device` is the simulated
// device state (dp_read reads, dp_write writes); reject_writes=true
// answers every dp_write with "rejected".
struct Harness {
    DatapointManager manager;
    std::vector<protocol::RequestSpec> requests;
    std::map<std::string, json> device{{"Fon_Min_Pressure", 2.0}, {"Fon_Max_Pressure", 3.5},
                                       {"Fon_Event_Label", 0}};
    bool reject_writes = false;

    Harness()
    {
        manager.bind(
            [this](protocol::RequestSpec spec, protocol::ResponseHandler handler) {
                requests.push_back(spec);
                if (spec.type == "dp_read") {
                    json dp = json::object();
                    for (const auto& name : spec.body["names"]) {
                        const auto it = device.find(name.get<std::string>());
                        if (it != device.end()) dp[it->first] = it->second;
                    }
                    handler(json{{"type", "dp_report"}, {"dp", dp}});
                } else if (spec.type == "dp_write") {
                    if (reject_writes) {
                        handler(json{{"type", "dp_write_result"}, {"status", "rejected"}});
                        return;
                    }
                    for (const auto& [k, v] : spec.body["dp"].items()) device[k] = v;
                    handler(json{{"type", "dp_write_result"}, {"status", "applied"},
                                 {"readback", spec.body["dp"]}});
                }
            },
            [](std::function<void()> work) -> Status { work(); return ok(); });
    }

    std::size_t writes() const
    {
        std::size_t n = 0;
        for (const auto& r : requests) if (r.type == "dp_write") n++;
        return n;
    }
};

}  // namespace

// Only RW datapoints are both readable and restorable.
TEST_CASE("capture refuses empty, unknown and non-RW selections")
{
    Harness h;
    auto empty = DatapointRestoreGuard::capture(h.manager, {});
    REQUIRE_FALSE(empty.has_value());
    CHECK(empty.error().code == ErrorCode::EmptySelection);

    auto unknown = DatapointRestoreGuard::capture(h.manager, {"Nope"});
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().code == ErrorCode::UnknownDatapoint);
    CHECK(unknown.error().datapoint == "Nope");

    auto read_only = DatapointRestoreGuard::capture(h.manager, {"Fon_Current_Pressure"});
    REQUIRE_FALSE(read_only.has_value());
    CHECK(read_only.error().code == ErrorCode::ReadOnlyDatapoint);

    // Write-only datapoints (if the catalog has any) are not readable.
    for (const auto& d : catalog::all()) {
        if (d.access != Access::WriteOnly) continue;
        auto write_only = DatapointRestoreGuard::capture(h.manager, {std::string(d.name)});
        REQUIRE_FALSE(write_only.has_value());
        CHECK(write_only.error().code == ErrorCode::ReadOnlyDatapoint);
    }
    CHECK(h.requests.empty());   // nothing went to the device
}

TEST_CASE("capture reads the baseline and restore writes it back atomically")
{
    Harness h;
    auto guard = DatapointRestoreGuard::capture(h.manager, {"Fon_Min_Pressure", "Fon_Max_Pressure"});
    REQUIRE(guard.has_value());
    CHECK(guard->armed());
    CHECK(guard->baseline().size() == 2);
    REQUIRE(h.requests.size() == 1);
    CHECK(h.requests[0].type == "dp_read");

    REQUIRE(h.manager.write(dp::Fon_Min_Pressure, 1.5f).has_value());
    CHECK(h.device["Fon_Min_Pressure"] == 1.5);

    // restore() writes both baseline values back in ONE dp_write.
    auto restored = guard->restore();
    REQUIRE(restored.has_value());
    CHECK(restored->applied());
    CHECK_FALSE(guard->armed());
    CHECK(h.requests.back().type == "dp_write");
    CHECK(h.requests.back().body["dp"].size() == 2);
    CHECK(h.device["Fon_Min_Pressure"] == 2.0);
    CHECK(h.requests.back().priority == protocol::OperationPriority::InteractiveControl);
}

TEST_CASE("destructor restores when still armed, not after restore or dismiss")
{
    Harness h;
    // 1) Armed guard: the destructor restores the initial value 0.
    {
        auto guard = DatapointRestoreGuard::capture(h.manager, {"Fon_Event_Label"});
        REQUIRE(guard.has_value());
        REQUIRE(h.manager.write(dp::Fon_Event_Label, std::uint8_t{5}).has_value());
    }
    CHECK(h.writes() == 2);          // test write + destructor restore
    CHECK(h.device["Fon_Event_Label"] == 0);

    // 2) Explicit restore(): exactly one write, the destructor does nothing.
    {
        auto guard = DatapointRestoreGuard::capture(h.manager, {"Fon_Event_Label"});
        REQUIRE(guard.has_value());
        REQUIRE(guard->restore().has_value());
    }
    CHECK(h.writes() == 3);          // no second restore

    // 3) dismiss(): the change to 7 is meant to stay deliberately.
    {
        auto guard = DatapointRestoreGuard::capture(h.manager, {"Fon_Event_Label"});
        REQUIRE(guard.has_value());
        REQUIRE(h.manager.write(dp::Fon_Event_Label, std::uint8_t{7}).has_value());
        guard->dismiss();
        CHECK_FALSE(guard->armed());
    }
    CHECK(h.writes() == 4);          // only the test write
    CHECK(h.device["Fon_Event_Label"] == 7);
}

TEST_CASE("move transfers the armed state exactly once")
{
    Harness h;
    std::size_t writes_after_move = 0;
    {
        auto source = DatapointRestoreGuard::capture(h.manager, {"Fon_Event_Label"});
        REQUIRE(source.has_value());
        {
            DatapointRestoreGuard moved = std::move(*source);
            CHECK(moved.armed());
            CHECK_FALSE(source->armed());
            REQUIRE(h.manager.write(dp::Fon_Event_Label, std::uint8_t{3}).has_value());
        }
        CHECK(h.device["Fon_Event_Label"] == 0);
        writes_after_move = h.writes();
    }   // the moved-from guard does not restore once more
    CHECK(h.writes() == writes_after_move);
}

TEST_CASE("move assignment restores the previous guard before taking over")
{
    Harness h;
    auto first = DatapointRestoreGuard::capture(h.manager, {"Fon_Event_Label"});
    auto second = DatapointRestoreGuard::capture(h.manager, {"Fon_Min_Pressure"});
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    REQUIRE(h.manager.write(dp::Fon_Event_Label, std::uint8_t{4}).has_value());

    *first = std::move(*second);   // first was armed -> restore of Fon_Event_Label
    CHECK(h.device["Fon_Event_Label"] == 0);
    CHECK(first->armed());
    CHECK(first->baseline().contains("Fon_Min_Pressure"));
    CHECK_FALSE(second->armed());
}

// A rejected restore has no feedback path here (log only) and is
// not retried.
TEST_CASE("move assignment takes over even when the device rejects the restore")
{
    Harness h;
    auto first = DatapointRestoreGuard::capture(h.manager, {"Fon_Event_Label"});
    auto second = DatapointRestoreGuard::capture(h.manager, {"Fon_Min_Pressure"});
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());

    h.reject_writes = true;
    *first = std::move(*second);
    CHECK(h.writes() == 1);
    CHECK(first->armed());
    CHECK(first->baseline().contains("Fon_Min_Pressure"));
    first->dismiss();
}

// dismiss() so that the destructor does not write back.
TEST_CASE("capture_all_writable covers every RW point minus the exclusions")
{
    Harness h;
    std::size_t rw = 0;
    for (const auto& d : catalog::all()) if (d.access == Access::ReadWrite) rw++;

    auto guard = DatapointRestoreGuard::capture_all_writable(h.manager, {"Network_Save", "Log_Command"});
    REQUIRE(guard.has_value());
    guard->dismiss();
    REQUIRE(h.requests.size() == 1);
    const auto& names = h.requests[0].body["names"];
    CHECK(names.size() == rw - 2);
    for (const auto& name : names) {
        CHECK(name != "Network_Save");
        CHECK(name != "Log_Command");
        CHECK(catalog::find(name.get<std::string>())->access == Access::ReadWrite);
    }
}

TEST_CASE("a rejected restore is reported as a result and leaves the guard disarmed")
{
    Harness h;
    auto guard = DatapointRestoreGuard::capture(h.manager, {"Fon_Event_Label"});
    REQUIRE(guard.has_value());
    h.reject_writes = true;
    auto restored = guard->restore();
    REQUIRE(restored.has_value());
    CHECK_FALSE(restored->applied());
    CHECK_FALSE(guard->armed());
}

TEST_CASE("baseline read failure propagates as the capture error")
{
    DatapointManager unbound;   // no bind -> sync_wait reports Internal
    auto guard = DatapointRestoreGuard::capture(unbound, {"Fon_Event_Label"});
    REQUIRE_FALSE(guard.has_value());
    CHECK(guard.error().domain == ErrorDomain::Internal);
}

// Regression: if the device does not deliver all requested datapoints, an
// incomplete baseline arose silently - the missing datapoint would
// never have been restored.
TEST_CASE("capture fails when the device does not return every requested point")
{
    Harness h;
    h.device.erase("Fon_Max_Pressure");   // device does not know/deliver the datapoint

    auto guard = DatapointRestoreGuard::capture(
        h.manager, {"Fon_Min_Pressure", "Fon_Max_Pressure"});
    REQUIRE_FALSE(guard.has_value());
    CHECK(guard.error().datapoint == "Fon_Max_Pressure");
    CHECK(h.writes() == 0);
}
