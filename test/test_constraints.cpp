// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Cross-field constraints (mirror of the firmware's dp_constraints_ok).
#include <catch2/catch_test_macros.hpp>

#include <fountainer/datapoints/constraints.hpp>
#include <fountainer/datapoints/manager.hpp>

using namespace fountainer;

namespace {

// Datapoint name -> value; whatever is missing counts as unknown to the rules.
using Values = std::map<std::string, double>;

Status check(const Values& values)
{
    return check_cross_constraints([&](std::string_view name) -> std::optional<double> {
        const auto it = values.find(std::string(name));
        if (it == values.end()) return std::nullopt;
        return it->second;
    });
}

// Field of the first violated rule; "" = all satisfied, "?" = error names no field.
std::string violating_field(const Values& values)
{
    auto status = check(values);
    if (status) return "";
    return status.error().datapoint.value_or("?");
}

}  // namespace

TEST_CASE("pressure chain: strict ordering, equality is a violation")
{
    CHECK(check({{"Fon_Min_Pressure", 2.0}, {"Fon_Max_Pressure", 3.5}}));
    CHECK(violating_field({{"Fon_Min_Pressure", 3.5}, {"Fon_Max_Pressure", 3.5}}) == "Fon_Max_Pressure");
    CHECK(violating_field({{"Fon_Min_Pressure", 3.6}, {"Fon_Max_Pressure", 3.5}}) == "Fon_Max_Pressure");

    CHECK(check({{"Fon_Max_Pressure", 3.5}, {"Fon_Alert_High_Pressure", 4.5}}));
    CHECK(violating_field({{"Fon_Max_Pressure", 4.5}, {"Fon_Alert_High_Pressure", 4.5}}) == "Fon_Alert_High_Pressure");

    CHECK(check({{"Fon_Alert_Low_Pressure", 0.3}, {"Fon_Min_Pressure", 2.0}}));
    CHECK(violating_field({{"Fon_Alert_Low_Pressure", 2.0}, {"Fon_Min_Pressure", 2.0}}) == "Fon_Alert_Low_Pressure");

    // Complete chain, only one link broken -> exactly this field.
    CHECK(violating_field({{"Fon_Alert_Low_Pressure", 0.3}, {"Fon_Min_Pressure", 2.0},
                           {"Fon_Max_Pressure", 3.5}, {"Fon_Alert_High_Pressure", 3.0}}) == "Fon_Alert_High_Pressure");
}

TEST_CASE("runtime rules: Max_On >= 10, Min_On < Max_On, Dry_Run_Detect < Max_On")
{
    CHECK(check({{"Fon_Max_On_Time", 10.0}}));
    CHECK(violating_field({{"Fon_Max_On_Time", 9.999}}) == "Fon_Max_On_Time");
    CHECK(violating_field({{"Fon_Max_On_Time", 0.0}}) == "Fon_Max_On_Time");

    CHECK(check({{"Fon_Min_On_Time", 30.0}, {"Fon_Max_On_Time", 300.0}}));
    CHECK(violating_field({{"Fon_Min_On_Time", 300.0}, {"Fon_Max_On_Time", 300.0}}) == "Fon_Min_On_Time");
    CHECK(violating_field({{"Fon_Min_On_Time", 301.0}, {"Fon_Max_On_Time", 300.0}}) == "Fon_Min_On_Time");

    CHECK(check({{"Fon_Dry_Run_Detect_Time", 30.0}, {"Fon_Max_On_Time", 300.0}}));
    CHECK(violating_field({{"Fon_Dry_Run_Detect_Time", 300.0}, {"Fon_Max_On_Time", 300.0}}) == "Fon_Dry_Run_Detect_Time");

    // The Max_On rule triggers before the dependent rules.
    CHECK(violating_field({{"Fon_Min_On_Time", 5.0}, {"Fon_Max_On_Time", 5.0}}) == "Fon_Max_On_Time");
}

TEST_CASE("report interval 1..3600 inclusive")
{
    CHECK(check({{"Fon_Report_Interval", 1.0}}));
    CHECK(check({{"Fon_Report_Interval", 3600.0}}));
    CHECK(violating_field({{"Fon_Report_Interval", 0.0}}) == "Fon_Report_Interval");
    CHECK(violating_field({{"Fon_Report_Interval", 3601.0}}) == "Fon_Report_Interval");
}

// The final check is left to the firmware, so a rule only applies
// with fully known operands.
TEST_CASE("unknown operands skip the rule; empty lookup passes")
{
    CHECK(check({}));
    CHECK(check({{"Fon_Min_Pressure", 9.0}}));            // Max unknown
    CHECK(check({{"Fon_Alert_High_Pressure", 0.1}}));     // Max unknown
    CHECK(check({{"Fon_Min_On_Time", 9999.0}}));          // Max_On unknown
    CHECK(check({{"Something_Else", 1.0}}));
}

TEST_CASE("violations carry ConstraintViolation and a readable rule text")
{
    auto status = check({{"Fon_Min_Pressure", 5.0}, {"Fon_Max_Pressure", 1.0}});
    REQUIRE_FALSE(status.has_value());
    CHECK(status.error().domain == ErrorDomain::Validation);
    CHECK(status.error().code == ErrorCode::ConstraintViolation);
    CHECK(status.error().message.find("Fon_Min_Pressure must be < Fon_Max_Pressure") != std::string::npos);
}

TEST_CASE("write-set overload prefers planned values and falls back per field")
{
    DatapointWriteSet planned;
    planned.set(dp::Fon_Max_Pressure, 1.5f);
    auto fallback = [](std::string_view name) -> std::optional<double> {
        if (name == "Fon_Min_Pressure") return 2.0;        // cache: Min 2.0 > planned Max 1.5
        if (name == "Fon_Max_Pressure") return 3.5;        // must NOT win
        return std::nullopt;
    };
    auto status = check_cross_constraints(planned, fallback);
    REQUIRE_FALSE(status.has_value());
    CHECK(status.error().datapoint == "Fon_Max_Pressure");

    // Without the fallback Min is missing -> no rule applicable.
    CHECK(check_cross_constraints(planned, nullptr));

    // String values in the set do not count as numeric operands.
    DatapointWriteSet text;
    text.set(dp::Fon_Event_Label, std::uint8_t{1});
    CHECK(text.set("Network_SSID", DatapointValue{std::string("lab")}));
    CHECK(check_cross_constraints(text, nullptr));
}

TEST_CASE("manager validate_staged combines range check and cross constraints with the cache")
{
    DatapointManager manager;
    manager.ingest_report({{"Fon_Max_On_Time", 300}, {"Fon_Min_Pressure", 2.0}, {"Fon_Max_Pressure", 3.5},
                           {"Fon_Alert_High_Pressure", 4.5}, {"Fon_Alert_Low_Pressure", 0.3}},
                          DatapointSource::ExplicitRead, std::nullopt);

    // Min_On 299 < cached Max_On 300: valid.
    REQUIRE(manager.stage(dp::Fon_Min_On_Time, std::uint16_t{299}));
    CHECK(manager.validate_staged());

    // Min_On 300 == cached Max_On 300: violation at the staged field.
    manager.discard_staged();
    REQUIRE(manager.stage(dp::Fon_Min_On_Time, std::uint16_t{300}));
    auto against_cache = manager.validate_staged();
    REQUIRE_FALSE(against_cache.has_value());
    CHECK(against_cache.error().code == ErrorCode::ConstraintViolation);
    CHECK(against_cache.error().datapoint == "Fon_Min_On_Time");

    // The error can also be reported at a field that is only cached.
    manager.discard_staged();
    REQUIRE(manager.stage(dp::Fon_Max_Pressure, 4.5f));   // == Alert_High in the cache
    CHECK(manager.validate_staged().error().datapoint == "Fon_Alert_High_Pressure");

    // The single-value check runs before the cross-field rules.
    manager.discard_staged();
    REQUIRE(manager.stage(dp::Fon_Max_Pressure, 50.0f));  // single value outside 0..10
    CHECK(manager.validate_staged().error().code == ErrorCode::OutOfRange);

    // Planned values win against the cache: Min AND Max newly set.
    manager.discard_staged();
    REQUIRE(manager.stage(dp::Fon_Min_Pressure, 3.8f));
    REQUIRE(manager.stage(dp::Fon_Max_Pressure, 4.2f));
    CHECK(manager.validate_staged());

    // Empty staging is vacuously valid, but commit() rejects it.
    manager.discard_staged();
    CHECK_FALSE(manager.has_staged_changes());
    CHECK(manager.validate_staged());
    CHECK(manager.commit().error().code == ErrorCode::EmptySelection);
}
