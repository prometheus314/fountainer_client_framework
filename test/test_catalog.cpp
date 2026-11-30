// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Catalog invariants and drift detection against the firmware's dp_list.def.
// Without a firmware checkout only the drift test is skipped.
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <fstream>
#include <regex>
#include <set>

#include <fountainer/datapoints/catalog.hpp>
#include <fountainer/datapoints/poller.hpp>

using namespace fountainer;

// Path to the firmware's dp_list.def; set by the build if a firmware
// checkout was found. Empty = the drift test is skipped.
#ifndef FOUNTAINER_DP_LIST_DEF
#define FOUNTAINER_DP_LIST_DEF ""
#endif

namespace {

// One DP(...) line of the dp_list.def.
struct DefEntry {
    std::string name, type, access, persist;
    int nvs_id = 0;
    double min = 0, max = 0;
};

// "NAN" = unbounded; a C float suffix f/F is removed before parsing.
double parse_bound(std::string text)
{
    if (text == "NAN") return std::numeric_limits<double>::quiet_NaN();
    if (!text.empty() && (text.back() == 'f' || text.back() == 'F')) text.pop_back();
    return std::stod(text);
}

// Reads all DP(...) lines in file order; unreadable file = empty list.
std::vector<DefEntry> parse_dp_list(const std::string& path)
{
    std::vector<DefEntry> out;
    std::ifstream in(path);
    if (!in) return out;
    static const std::regex line_re(
        R"(^\s*DP\(\s*([A-Za-z0-9_]+)\s*,\s*([A-Z0-9]+)\s*,\s*(RO|RW|WO)\s*,\s*(VOLATILE|NVS|STATIC)\s*,\s*(\d+)\s*,\s*([^,]+),\s*([^,]+),\s*([^,]+),)");
    std::string line;
    while (std::getline(in, line)) {
        std::smatch m;
        if (!std::regex_search(line, m, line_re)) continue;
        DefEntry e;
        e.name = m[1];
        e.type = m[2];
        e.access = m[3];
        e.persist = m[4];
        e.nvs_id = std::stoi(m[5]);
        e.min = parse_bound(m[7]);
        e.max = parse_bound(m[8]);
        out.push_back(std::move(e));
    }
    return out;
}

// Type name as spelled in the dp_list.def; the test's own table,
// independent of the library's to_string(DatapointType).
std::string type_name(DatapointType t)
{
    switch (t) {
    case DatapointType::Bool: return "BOOL";
    case DatapointType::U8:   return "U8";
    case DatapointType::U16:  return "U16";
    case DatapointType::U32:  return "U32";
    case DatapointType::U64:  return "U64";
    case DatapointType::I8:   return "I8";
    case DatapointType::I16:  return "I16";
    case DatapointType::I32:  return "I32";
    case DatapointType::F32:  return "F32";
    case DatapointType::Enum: return "ENUM";
    case DatapointType::Str:  return "STR";
    }
    return "?";
}

// NaN only matches NaN; otherwise float precision (dp_list.def uses float literals).
bool same_bound(double a, double b)
{
    if (std::isnan(a) || std::isnan(b)) return std::isnan(a) && std::isnan(b);
    return static_cast<float>(a) == static_cast<float>(b);
}

}  // namespace

TEST_CASE("catalog invariants: unique names and nvs ids, index == position, consistent flags")
{
    std::set<std::string_view> names;
    std::set<std::uint16_t> nvs_ids;
    std::uint16_t expected_index = 0;
    for (const auto& d : catalog::all()) {
        CHECK(d.index == expected_index++);
        CHECK(names.insert(d.name).second);
        CHECK_FALSE(d.name.empty());
        CHECK(catalog::find(d.name) == &d);
        CHECK(&catalog::at(d.index) == &d);
        CHECK(&catalog::at(static_cast<DatapointId>(d.index)) == &d);

        // NVS IDs only for NVS datapoints, and there unique and > 0.
        if (d.persistence == Persistence::Nvs) {
            CHECK(d.nvs_id > 0);
            CHECK(nvs_ids.insert(d.nvs_id).second);
        } else {
            CHECK(d.nvs_id == 0);
        }

        // Limits only make sense for numeric types; min <= max where both are set.
        if (!std::isnan(d.min) && !std::isnan(d.max)) CHECK(d.min <= d.max);
        if (d.type == DatapointType::Str || d.type == DatapointType::Bool || d.type == DatapointType::U64) {
            CHECK(std::isnan(d.min));
            CHECK(std::isnan(d.max));
        }
        if (d.access == Access::WriteOnly) CHECK(d.poll_class == PollClass::Disabled);
    }
    CHECK(names.size() == kDatapointCount);
    CHECK(catalog::all_names().size() == kDatapointCount);
    CHECK(catalog::find("fon_current_pressure") == nullptr);   // case-sensitive
    CHECK(catalog::find("") == nullptr);
    CHECK(catalog::find("Does_Not_Exist") == nullptr);
}

TEST_CASE("access and persistence helpers partition the catalog")
{
    const auto ro = catalog::names_with_access(Access::ReadOnly).size();
    const auto rw = catalog::names_with_access(Access::ReadWrite).size();
    const auto wo = catalog::names_with_access(Access::WriteOnly).size();
    CHECK(ro + rw + wo == kDatapointCount);

    const auto vol = catalog::names_with_persistence(Persistence::Volatile).size();
    const auto nvs = catalog::names_with_persistence(Persistence::Nvs).size();
    const auto stat = catalog::names_with_persistence(Persistence::Static).size();
    CHECK(vol + nvs + stat == kDatapointCount);

    std::size_t by_class = 0;
    for (auto pc : {PollClass::Realtime, PollClass::Status, PollClass::Config, PollClass::OnConnect, PollClass::Disabled})
        by_class += catalog::names_with_poll_class(pc).size();
    CHECK(by_class == kDatapointCount);

    // Sensitive/command datapoints are excluded from polling.
    const auto disabled = catalog::names_with_poll_class(PollClass::Disabled);
    for (const char* name : {"Network_Password", "Backup_Password", "Network_Save", "Log_Command"}) {
        CHECK(std::find(disabled.begin(), disabled.end(), name) != disabled.end());
    }
}

TEST_CASE("typed constants agree with the descriptor table")
{
    CHECK(dp::Fon_Pressure_Manual.descriptor().type == DatapointType::Bool);
    CHECK(dp::Fon_Pressure_Manual.descriptor().access == Access::ReadWrite);
    CHECK(dp::Fon_Pressure_Manual.descriptor().persistence == Persistence::Volatile);
    CHECK(dp::Fon_Pressure_Value.descriptor().type == DatapointType::F32);
    CHECK(dp::Fon_Pressure_Value.descriptor().max == 100.0);
    CHECK(dp::Fon_Pressure_Value.descriptor().metadata.unit == "bar");
    CHECK(dp::Fon_Relay_Output.descriptor().access == Access::ReadOnly);
    CHECK(dp::Fon_Current_State.descriptor().type == DatapointType::Enum);
    CHECK(dp::Fon_Pump_Command.descriptor().max == 5.0);
    STATIC_CHECK(std::is_same_v<decltype(dp::Fon_Pressure_Value)::value_type, float>);
    STATIC_CHECK(std::is_same_v<decltype(dp::Device_Serial_Number)::value_type, std::uint64_t>);
    STATIC_CHECK(WritableDatapoint<decltype(dp::Fon_Pressure_Manual)>);
    STATIC_CHECK(!WritableDatapoint<decltype(dp::Fon_Relay_Output)>);
}

// Pinned key figures: after a change to the dp_list.def and regeneration
// this test must be updated deliberately.
TEST_CASE("catalog matches the firmware inventory")
{
    CHECK(kDatapointCount == 124);
    CHECK(kDatapointSchemaHash == "440b5e829411ba4177976b02932a9926");

    std::size_t read_only = 0, read_write = 0, volatile_count = 0, nvs = 0,
                static_count = 0;
    for (const auto& d : catalog::all()) {
        if (d.access == Access::ReadOnly) read_only++;
        if (d.access == Access::ReadWrite) read_write++;
        if (d.persistence == Persistence::Volatile) volatile_count++;
        if (d.persistence == Persistence::Nvs) nvs++;
        if (d.persistence == Persistence::Static) static_count++;
    }
    // Count from the dp_list.def of firmware 4.45.x (main, without scripting).
    CHECK(read_only == 72);
    CHECK(read_write == 52);
    CHECK(volatile_count == 68);
    CHECK(nvs == 52);
    CHECK(static_count == 4);
    // The catalog currently has no WriteOnly datapoint.
    CHECK(read_only + read_write == kDatapointCount);
    CHECK(volatile_count + nvs + static_count == kDatapointCount);
}

// Catches the firmware changing datapoints without generated.hpp being regenerated.
TEST_CASE("generated catalog matches the firmware dp_list.def")
{
    const std::string path = FOUNTAINER_DP_LIST_DEF;
    if (path.empty()) SKIP("firmware checkout not available (FOUNTAINER_DP_LIST_DEF unset)");
    const auto entries = parse_dp_list(path);
    if (entries.empty()) SKIP("dp_list.def not readable: " + path);

    INFO("dp_list.def: " << path);
    REQUIRE(entries.size() == kDatapointCount);

    // Position-wise comparison: order in the file = catalog index.
    std::size_t i = 0;
    for (const auto& e : entries) {
        const auto& d = catalog::at(static_cast<std::uint16_t>(i++));
        INFO("entry " << i << ": " << e.name);
        CHECK(d.name == e.name);
        CHECK(type_name(d.type) == e.type);
        CHECK(to_string(d.access) == e.access);
        CHECK(to_string(d.persistence) == e.persist);
        CHECK(d.nvs_id == e.nvs_id);
        CHECK(same_bound(d.min, e.min));
        CHECK(same_bound(d.max, e.max));
    }
}
