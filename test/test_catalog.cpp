// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Katalog-Invarianten und Drift-Erkennung: der generierte Katalog muss zur
// dp_list.def der Firmware passen (Name, Reihenfolge, Typ, Zugriff,
// Persistenz, NVS-ID, Grenzen). Ohne Firmware-Checkout wird der Drift-Test
// uebersprungen; die Invarianten und die festgeschriebenen Kennzahlen
// (Anzahl, Schema-Hash, Verteilung) laufen immer.
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <fstream>
#include <regex>
#include <set>

#include <fountainer/datapoints/catalog.hpp>
#include <fountainer/datapoints/poller.hpp>

using namespace fountainer;

// Pfad zur dp_list.def der Firmware; wird vom Build gesetzt, wenn ein
// Firmware-Checkout gefunden wurde. Leer = Drift-Test wird uebersprungen.
#ifndef FOUNTAINER_DP_LIST_DEF
#define FOUNTAINER_DP_LIST_DEF ""
#endif

namespace {

// Eine DP(...)-Zeile der dp_list.def, reduziert auf die Felder, die mit dem
// generierten Katalog verglichen werden.
struct DefEntry {
    std::string name, type, access, persist;
    int nvs_id = 0;
    double min = 0, max = 0;
};

// Wandelt eine Grenze aus der dp_list.def in double: "NAN" (unbeschraenkt)
// wird zu NaN, ein C-Float-Suffix f/F wird vor dem Parsen entfernt.
double parse_bound(std::string text)
{
    if (text == "NAN") return std::numeric_limits<double>::quiet_NaN();
    if (!text.empty() && (text.back() == 'f' || text.back() == 'F')) text.pop_back();
    return std::stod(text);
}

// Liest alle DP(...)-Zeilen der Datei in Dateireihenfolge ein: Name, Typ,
// Zugriff, Persistenz, NVS-ID sowie min/max (das Feld davor wird nur
// uebersprungen). Nicht passende Zeilen werden ignoriert; eine nicht lesbare
// Datei ergibt eine leere Liste.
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

// Typname in der Schreibweise der dp_list.def; eigene Tabelle des Tests,
// unabhaengig von to_string(DatapointType) der Bibliothek.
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

// Vergleicht zwei Grenzen: NaN (unbeschraenkt) passt nur zu NaN, sonst wird
// in float-Genauigkeit verglichen (die dp_list.def notiert Float-Literale).
bool same_bound(double a, double b)
{
    if (std::isnan(a) || std::isnan(b)) return std::isnan(a) && std::isnan(b);
    return static_cast<float>(a) == static_cast<float>(b);
}

}  // namespace

// Strukturelle Invarianten jedes Katalogeintrags, unabhaengig von der
// Firmware-Datei: index entspricht der Tabellenposition, Namen sind nicht
// leer und eindeutig, und Suche per Name, Index und DatapointId fuehrt auf
// denselben Eintrag. NVS-IDs gibt es genau fuer NVS-Punkte und dort
// paarweise verschieden, Grenzen sind geordnet und fehlen bei STR/BOOL/U64,
// Write-only-Punkte werden nie gepollt. Die Namenssuche ist case-sensitiv
// und findet weder "" noch einen unbekannten Namen.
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

        // NVS-IDs nur fuer NVS-Punkte, und dort eindeutig > 0.
        if (d.persistence == Persistence::Nvs) {
            CHECK(d.nvs_id > 0);
            CHECK(nvs_ids.insert(d.nvs_id).second);
        } else {
            CHECK(d.nvs_id == 0);
        }

        // Grenzen nur fuer numerische Typen sinnvoll; min <= max wo beide gesetzt.
        if (!std::isnan(d.min) && !std::isnan(d.max)) CHECK(d.min <= d.max);
        if (d.type == DatapointType::Str || d.type == DatapointType::Bool || d.type == DatapointType::U64) {
            CHECK(std::isnan(d.min));
            CHECK(std::isnan(d.max));
        }
        // Write-only Punkte sind nie pollbar.
        if (d.access == Access::WriteOnly) CHECK(d.poll_class == PollClass::Disabled);
    }
    CHECK(names.size() == kDatapointCount);
    CHECK(catalog::all_names().size() == kDatapointCount);
    CHECK(catalog::find("fon_current_pressure") == nullptr);   // case-sensitiv
    CHECK(catalog::find("") == nullptr);
    CHECK(catalog::find("Does_Not_Exist") == nullptr);
}

// Die Filterfunktionen names_with_access/_persistence/_poll_class zerlegen
// den Katalog jeweils vollstaendig: die Teilmengen aller Auspraegungen
// summieren sich zu kDatapointCount. Zusaetzlich muessen Passwort- und
// Kommando-Punkte in der Poll-Klasse Disabled liegen.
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

    // Sensible/Kommando-Punkte sind vom Polling ausgenommen.
    const auto disabled = catalog::names_with_poll_class(PollClass::Disabled);
    for (const char* name : {"Network_Password", "Backup_Password", "Network_Save", "Log_Command"}) {
        CHECK(std::find(disabled.begin(), disabled.end(), name) != disabled.end());
    }
}

// Stichproben: die typisierten dp::-Konstanten muessen dieselben Angaben
// tragen wie ihr Tabelleneintrag (Typ, Zugriff, Persistenz, Maximum,
// Einheit), und ihr C++-value_type sowie das WritableDatapoint-Concept
// muessen zum Wire-Typ bzw. Zugriff passen (zur Uebersetzungszeit geprueft).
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

// Festgeschriebene Kennzahlen des generierten Katalogs: Anzahl der Punkte,
// Schema-Hash sowie die Verteilung nach Zugriff (RO/RW) und Persistenz
// (VOLATILE/NVS/STATIC). Aendert sich die dp_list.def der Firmware und wird
// der Katalog neu generiert, muss dieser Test bewusst nachgezogen werden.
TEST_CASE("catalog matches the firmware inventory")
{
    CHECK(kDatapointCount == 141);
    CHECK(kDatapointSchemaHash == "3075359ad7dc71da02c5ee0964448364");

    std::size_t read_only = 0, read_write = 0, volatile_count = 0, nvs = 0,
                static_count = 0;
    for (const auto& d : catalog::all()) {
        if (d.access == Access::ReadOnly) read_only++;
        if (d.access == Access::ReadWrite) read_write++;
        if (d.persistence == Persistence::Volatile) volatile_count++;
        if (d.persistence == Persistence::Nvs) nvs++;
        if (d.persistence == Persistence::Static) static_count++;
    }
    // Zaehlung aus dp_list.def der Firmware 4.42.x (Scripting + Web-UI).
    CHECK(read_only == 84);
    CHECK(read_write == 57);
    CHECK(volatile_count == 81);
    CHECK(nvs == 56);
    CHECK(static_count == 4);
    // Der Katalog kennt derzeit keinen WriteOnly-Punkt.
    CHECK(read_only + read_write == kDatapointCount);
    CHECK(volatile_count + nvs + static_count == kDatapointCount);
}

// Drift-Erkennung gegen die Firmware: jede DP(...)-Zeile der dp_list.def
// muss an derselben Position im generierten Katalog stehen und in Name, Typ,
// Zugriff, Persistenz, NVS-ID und Grenzen uebereinstimmen. Faellt auf, wenn
// die Firmware Punkte aendert und generated.hpp nicht neu erzeugt wurde.
TEST_CASE("generated catalog matches the firmware dp_list.def")
{
    // Ohne Firmware-Datei wird uebersprungen statt fehlzuschlagen.
    const std::string path = FOUNTAINER_DP_LIST_DEF;
    if (path.empty()) SKIP("firmware checkout not available (FOUNTAINER_DP_LIST_DEF unset)");
    const auto entries = parse_dp_list(path);
    if (entries.empty()) SKIP("dp_list.def not readable: " + path);

    INFO("dp_list.def: " << path);
    REQUIRE(entries.size() == kDatapointCount);

    // Positionsweiser Vergleich: Reihenfolge der Datei = Katalogindex.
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
