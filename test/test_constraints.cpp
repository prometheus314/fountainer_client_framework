// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Cross-Field-Constraints (Spiegel von dp_constraints_ok der Firmware):
// jede Regel einzeln mit Grenzwerten, Feldzuordnung, Fallback-Lookup und
// das Zusammenspiel mit dem Manager-Cache (validate_staged).
#include <catch2/catch_test_macros.hpp>

#include <fountainer/datapoints/constraints.hpp>
#include <fountainer/datapoints/manager.hpp>

using namespace fountainer;

namespace {

// Bekannte Operanden einer Pruefung: Datenpunktname -> numerischer Wert.
// Alles, was hier fehlt, gilt fuer die Regeln als unbekannt.
using Values = std::map<std::string, double>;

// Ruft die Lookup-Variante von check_cross_constraints mit `values` als
// einziger Wertequelle auf.
Status check(const Values& values)
{
    return check_cross_constraints([&](std::string_view name) -> std::optional<double> {
        const auto it = values.find(std::string(name));
        if (it == values.end()) return std::nullopt;
        return it->second;
    });
}

// Name des Datenpunkts, an dem die erste verletzte Regel gemeldet wird;
// "" wenn alle Regeln erfuellt sind, "?" wenn der Fehler kein Feld nennt.
std::string violating_field(const Values& values)
{
    auto status = check(values);
    if (status) return "";
    return status.error().datapoint.value_or("?");
}

}  // namespace

// Druckkette Alert_Low < Min < Max < Alert_High, jedes Glied einzeln: echt
// kleiner ist gueltig, Gleichheit und Vertauschung sind Verletzungen. Dabei
// wird geprueft, welchem Feld der Fehler zugeordnet wird (Min/Max -> Max,
// Max/Alert_High -> Alert_High, Alert_Low/Min -> Alert_Low).
TEST_CASE("pressure chain: strict ordering, equality is a violation")
{
    // Glied Min < Max.
    CHECK(check({{"Fon_Min_Pressure", 2.0}, {"Fon_Max_Pressure", 3.5}}));
    CHECK(violating_field({{"Fon_Min_Pressure", 3.5}, {"Fon_Max_Pressure", 3.5}}) == "Fon_Max_Pressure");
    CHECK(violating_field({{"Fon_Min_Pressure", 3.6}, {"Fon_Max_Pressure", 3.5}}) == "Fon_Max_Pressure");

    // Glied Max < Alert_High.
    CHECK(check({{"Fon_Max_Pressure", 3.5}, {"Fon_Alert_High_Pressure", 4.5}}));
    CHECK(violating_field({{"Fon_Max_Pressure", 4.5}, {"Fon_Alert_High_Pressure", 4.5}}) == "Fon_Alert_High_Pressure");

    // Glied Alert_Low < Min.
    CHECK(check({{"Fon_Alert_Low_Pressure", 0.3}, {"Fon_Min_Pressure", 2.0}}));
    CHECK(violating_field({{"Fon_Alert_Low_Pressure", 2.0}, {"Fon_Min_Pressure", 2.0}}) == "Fon_Alert_Low_Pressure");

    // Vollstaendige Kette, nur ein Glied kaputt -> genau dieses Feld.
    CHECK(violating_field({{"Fon_Alert_Low_Pressure", 0.3}, {"Fon_Min_Pressure", 2.0},
                           {"Fon_Max_Pressure", 3.5}, {"Fon_Alert_High_Pressure", 3.0}}) == "Fon_Alert_High_Pressure");
}

// Laufzeitregeln der Pumpe an ihren Grenzwerten: Max_On_Time muss
// mindestens 10 sein (10 ok, 9.999 nicht), Min_On_Time und
// Dry_Run_Detect_Time muessen echt kleiner als Max_On_Time sein (Gleichheit
// verletzt). Die Verletzung wird jeweils am abhaengigen Feld gemeldet; ist
// Max_On_Time selbst zu klein, hat dessen Regel Vorrang.
TEST_CASE("runtime rules: Max_On >= 10, Min_On < Max_On, Dry_Run_Detect < Max_On")
{
    // Untergrenze von Max_On_Time.
    CHECK(check({{"Fon_Max_On_Time", 10.0}}));
    CHECK(violating_field({{"Fon_Max_On_Time", 9.999}}) == "Fon_Max_On_Time");
    CHECK(violating_field({{"Fon_Max_On_Time", 0.0}}) == "Fon_Max_On_Time");

    // Min_On_Time < Max_On_Time.
    CHECK(check({{"Fon_Min_On_Time", 30.0}, {"Fon_Max_On_Time", 300.0}}));
    CHECK(violating_field({{"Fon_Min_On_Time", 300.0}, {"Fon_Max_On_Time", 300.0}}) == "Fon_Min_On_Time");
    CHECK(violating_field({{"Fon_Min_On_Time", 301.0}, {"Fon_Max_On_Time", 300.0}}) == "Fon_Min_On_Time");

    // Dry_Run_Detect_Time < Max_On_Time.
    CHECK(check({{"Fon_Dry_Run_Detect_Time", 30.0}, {"Fon_Max_On_Time", 300.0}}));
    CHECK(violating_field({{"Fon_Dry_Run_Detect_Time", 300.0}, {"Fon_Max_On_Time", 300.0}}) == "Fon_Dry_Run_Detect_Time");

    // Max_On-Regel schlaegt vor den abhaengigen Regeln an.
    CHECK(violating_field({{"Fon_Min_On_Time", 5.0}, {"Fon_Max_On_Time", 5.0}}) == "Fon_Max_On_Time");
}

// Fon_Report_Interval muss im Bereich 1..3600 liegen, beide Grenzen
// eingeschlossen: 1 und 3600 sind gueltig, 0 und 3601 werden am Feld selbst
// als Verletzung gemeldet.
TEST_CASE("report interval 1..3600 inclusive")
{
    CHECK(check({{"Fon_Report_Interval", 1.0}}));
    CHECK(check({{"Fon_Report_Interval", 3600.0}}));
    CHECK(violating_field({{"Fon_Report_Interval", 0.0}}) == "Fon_Report_Interval");
    CHECK(violating_field({{"Fon_Report_Interval", 3601.0}}) == "Fon_Report_Interval");
}

// Eine Regel greift nur, wenn alle ihre Operanden bekannt sind. Ein leerer
// Lookup, ein einzelner Wert ohne seinen Gegenspieler (auch ein fuer sich
// unplausibler) und voellig fremde Namen duerfen deshalb keine Verletzung
// ausloesen; die endgueltige Pruefung bleibt der Firmware ueberlassen.
TEST_CASE("unknown operands skip the rule; empty lookup passes")
{
    CHECK(check({}));
    CHECK(check({{"Fon_Min_Pressure", 9.0}}));            // Max unbekannt
    CHECK(check({{"Fon_Alert_High_Pressure", 0.1}}));     // Max unbekannt
    CHECK(check({{"Fon_Min_On_Time", 9999.0}}));          // Max_On unbekannt
    CHECK(check({{"Something_Else", 1.0}}));
}

// Aufbau des Fehlers bei einer Regelverletzung (Min 5.0 > Max 1.0): Domaene
// Validation, Code ConstraintViolation und eine Meldung, die die verletzte
// Regel im Klartext nennt.
TEST_CASE("violations carry ConstraintViolation and a readable rule text")
{
    auto status = check({{"Fon_Min_Pressure", 5.0}, {"Fon_Max_Pressure", 1.0}});
    REQUIRE_FALSE(status.has_value());
    CHECK(status.error().domain == ErrorDomain::Validation);
    CHECK(status.error().code == ErrorCode::ConstraintViolation);
    CHECK(status.error().message.find("Fon_Min_Pressure must be < Fon_Max_Pressure") != std::string::npos);
}

// Variante mit WriteSet + Fallback: fuer jedes Feld gilt zuerst der geplante
// Wert, nur fehlende Felder kommen aus dem Fallback. Ein geplantes Max von
// 1.5 kollidiert daher mit dem Fallback-Min 2.0, obwohl der Fallback auch
// ein passendes Max 3.5 anbieten wuerde. Ohne Fallback fehlt der Operand und
// die Regel entfaellt; String-Werte im Set gelten nicht als Operanden.
TEST_CASE("write-set overload prefers planned values and falls back per field")
{
    DatapointWriteSet planned;
    planned.set(dp::Fon_Max_Pressure, 1.5f);
    auto fallback = [](std::string_view name) -> std::optional<double> {
        if (name == "Fon_Min_Pressure") return 2.0;        // Cache: Min 2.0 > geplantes Max 1.5
        if (name == "Fon_Max_Pressure") return 3.5;        // darf NICHT gewinnen
        return std::nullopt;
    };
    auto status = check_cross_constraints(planned, fallback);
    REQUIRE_FALSE(status.has_value());
    CHECK(status.error().datapoint == "Fon_Max_Pressure");

    // Ohne Fallback fehlt Min -> keine Regel anwendbar.
    CHECK(check_cross_constraints(planned, nullptr));

    // String-Werte im Set zaehlen nicht als numerische Operanden.
    DatapointWriteSet text;
    text.set(dp::Fon_Event_Label, std::uint8_t{1});
    CHECK(text.set("Network_SSID", DatapointValue{std::string("lab")}));
    CHECK(check_cross_constraints(text, nullptr));
}

// validate_staged() des Managers prueft gestagte Werte zuerst einzeln gegen
// ihre Kataloggrenzen und dann gegen die Cross-Field-Regeln, wobei nicht
// gestagte Operanden aus dem Cache kommen. Durchgespielt werden: gueltig
// gegen den Cache, Verletzung gegen den Cache (zwei Regeln), Einzelwert
// ausserhalb des Bereichs, gestagte Werte ueberstimmen den Cache, und das
// leere Staging.
TEST_CASE("manager validate_staged combines range check and cross constraints with the cache")
{
    DatapointManager manager;
    // Cache mit einem gueltigen Ausgangszustand vorbelegen.
    manager.ingest_report({{"Fon_Max_On_Time", 300}, {"Fon_Min_Pressure", 2.0}, {"Fon_Max_Pressure", 3.5},
                           {"Fon_Alert_High_Pressure", 4.5}, {"Fon_Alert_Low_Pressure", 0.3}},
                          DatapointSource::ExplicitRead, std::nullopt);

    // Min_On 299 < gecachtes Max_On 300: gueltig.
    REQUIRE(manager.stage(dp::Fon_Min_On_Time, std::uint16_t{299}));
    CHECK(manager.validate_staged());

    // Min_On 300 == gecachtes Max_On 300: Verletzung am gestagten Feld.
    manager.discard_staged();
    REQUIRE(manager.stage(dp::Fon_Min_On_Time, std::uint16_t{300}));
    auto against_cache = manager.validate_staged();
    REQUIRE_FALSE(against_cache.has_value());
    CHECK(against_cache.error().code == ErrorCode::ConstraintViolation);
    CHECK(against_cache.error().datapoint == "Fon_Min_On_Time");

    // Der Fehler kann auch an einem nur gecachten Feld gemeldet werden.
    manager.discard_staged();
    REQUIRE(manager.stage(dp::Fon_Max_Pressure, 4.5f));   // == Alert_High im Cache
    CHECK(manager.validate_staged().error().datapoint == "Fon_Alert_High_Pressure");

    // Die Einzelwertpruefung laeuft vor den Cross-Field-Regeln.
    manager.discard_staged();
    REQUIRE(manager.stage(dp::Fon_Max_Pressure, 50.0f));  // Einzelwert ausserhalb 0..10
    CHECK(manager.validate_staged().error().code == ErrorCode::OutOfRange);

    // Geplante Werte gewinnen gegen den Cache: Min UND Max neu gesetzt.
    manager.discard_staged();
    REQUIRE(manager.stage(dp::Fon_Min_Pressure, 3.8f));
    REQUIRE(manager.stage(dp::Fon_Max_Pressure, 4.2f));
    CHECK(manager.validate_staged());

    // Leeres Staging ist vakuum-gueltig, commit() lehnt es aber ab.
    manager.discard_staged();
    CHECK_FALSE(manager.has_staged_changes());
    CHECK(manager.validate_staged());
    CHECK(manager.commit().error().code == ErrorCode::EmptySelection);
}
