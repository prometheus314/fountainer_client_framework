// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// DatapointRestoreGuard gegen einen Fake-Submit, der synchron antwortet:
// Baseline-Capture, Restore (explizit, Destruktor, Move), dismiss, Fehler.
#include <catch2/catch_test_macros.hpp>

#include <fountainer/datapoints/restore_guard.hpp>

using namespace fountainer;
using nlohmann::json;

namespace {

// Antwortet jedem Request sofort — damit funktionieren die synchronen
// Manager-Aufrufe mit einem Inline-Runner ohne zweiten Thread.
// `device` ist der simulierte Geraetezustand: dp_read liefert daraus,
// dp_write schreibt hinein (Antwort "applied" mit Readback). Mit
// reject_writes=true antwortet jedes dp_write mit "rejected" und laesst
// `device` unveraendert. `requests` protokolliert alle Requests.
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

    // Anzahl der bisher abgesetzten dp_write-Requests.
    std::size_t writes() const
    {
        std::size_t n = 0;
        for (const auto& r : requests) if (r.type == "dp_write") n++;
        return n;
    }
};

}  // namespace

// capture() prueft die Auswahl, bevor irgendetwas gelesen wird: leere Liste
// -> EmptySelection, unbekannter Name -> UnknownDatapoint (mit Namen), RO-
// und WO-Punkte -> ReadOnlyDatapoint, weil nur RW-Punkte sowohl lesbar als
// auch restaurierbar sind. In keinem Fall geht ein Request ans Geraet.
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

    // Write-only Punkte (falls der Katalog welche hat) sind nicht lesbar.
    for (const auto& d : catalog::all()) {
        if (d.access != Access::WriteOnly) continue;
        auto write_only = DatapointRestoreGuard::capture(h.manager, {std::string(d.name)});
        REQUIRE_FALSE(write_only.has_value());
        CHECK(write_only.error().code == ErrorCode::ReadOnlyDatapoint);
    }
    CHECK(h.requests.empty());   // nichts ging ans Geraet
}

// Normalfall: capture() liest die Baseline der zwei Punkte mit einem dp_read
// und liefert einen scharfen Guard. Nach einer Testaenderung am Geraet
// schreibt restore() beide Baseline-Werte in einem einzigen dp_write mit
// Prioritaet InteractiveControl zurueck, das Geraet hat wieder den
// Ausgangswert und der Guard ist entschaerft.
TEST_CASE("capture reads the baseline and restore writes it back atomically")
{
    Harness h;
    // Baseline erfassen.
    auto guard = DatapointRestoreGuard::capture(h.manager, {"Fon_Min_Pressure", "Fon_Max_Pressure"});
    REQUIRE(guard.has_value());
    CHECK(guard->armed());
    CHECK(guard->baseline().size() == 2);
    REQUIRE(h.requests.size() == 1);
    CHECK(h.requests[0].type == "dp_read");

    // Testschreibzugriff veraendert das Geraet ...
    REQUIRE(h.manager.write(dp::Fon_Min_Pressure, 1.5f).has_value());
    CHECK(h.device["Fon_Min_Pressure"] == 1.5);

    // ... restore() schreibt beide Baseline-Werte in EINEM dp_write zurueck.
    auto restored = guard->restore();
    REQUIRE(restored.has_value());
    CHECK(restored->applied());
    CHECK_FALSE(guard->armed());
    CHECK(h.requests.back().type == "dp_write");
    CHECK(h.requests.back().body["dp"].size() == 2);
    CHECK(h.device["Fon_Min_Pressure"] == 2.0);
    CHECK(h.requests.back().priority == protocol::OperationPriority::InteractiveControl);
}

// Verhalten des Destruktors in drei Szenarien, gemessen an der Zahl der
// dp_write-Requests: ein noch scharfer Guard restauriert beim Verlassen des
// Blocks; nach explizitem restore() schreibt der Destruktor nicht noch
// einmal; nach dismiss() schreibt er gar nicht und die Testaenderung bleibt
// im Geraet stehen.
TEST_CASE("destructor restores when still armed, not after restore or dismiss")
{
    Harness h;
    // 1) Scharfer Guard: Destruktor stellt den Ausgangswert 0 wieder her.
    {
        auto guard = DatapointRestoreGuard::capture(h.manager, {"Fon_Event_Label"});
        REQUIRE(guard.has_value());
        REQUIRE(h.manager.write(dp::Fon_Event_Label, std::uint8_t{5}).has_value());
    }
    CHECK(h.writes() == 2);          // Test-Write + Destruktor-Restore
    CHECK(h.device["Fon_Event_Label"] == 0);

    // 2) Explizites restore(): genau ein Write, der Destruktor tut nichts.
    {
        auto guard = DatapointRestoreGuard::capture(h.manager, {"Fon_Event_Label"});
        REQUIRE(guard.has_value());
        REQUIRE(guard->restore().has_value());
    }
    CHECK(h.writes() == 3);          // kein zweites Restore

    // 3) dismiss(): die Aenderung auf 7 soll bewusst bestehen bleiben.
    {
        auto guard = DatapointRestoreGuard::capture(h.manager, {"Fon_Event_Label"});
        REQUIRE(guard.has_value());
        REQUIRE(h.manager.write(dp::Fon_Event_Label, std::uint8_t{7}).has_value());
        guard->dismiss();
        CHECK_FALSE(guard->armed());
    }
    CHECK(h.writes() == 4);          // nur der Test-Write
    CHECK(h.device["Fon_Event_Label"] == 7);
}

// Move-Konstruktion uebertraegt die Verantwortung: der neue Guard ist
// scharf, die Quelle nicht mehr. Der Zielguard restauriert bei seinem Ende
// (Geraet wieder auf 0); die ausgeraeumte Quelle loest bei ihrer Zerstoerung
// keinen weiteren dp_write aus.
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
    }   // der ausgeraeumte Guard restauriert nicht noch einmal
    CHECK(h.writes() == writes_after_move);
}

// Move-Zuweisung auf einen noch scharfen Guard: dessen eigene Baseline wird
// zuerst restauriert (die Testaenderung an Fon_Event_Label verschwindet),
// dann uebernimmt er Baseline und Scharfzustand der Quelle, die entschaerft
// zurueckbleibt.
TEST_CASE("move assignment restores the previous guard before taking over")
{
    Harness h;
    auto first = DatapointRestoreGuard::capture(h.manager, {"Fon_Event_Label"});
    auto second = DatapointRestoreGuard::capture(h.manager, {"Fon_Min_Pressure"});
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    REQUIRE(h.manager.write(dp::Fon_Event_Label, std::uint8_t{4}).has_value());

    *first = std::move(*second);   // first war scharf -> Restore von Fon_Event_Label
    CHECK(h.device["Fon_Event_Label"] == 0);
    CHECK(first->armed());
    CHECK(first->baseline().contains("Fon_Min_Pressure"));
    CHECK_FALSE(second->armed());
}

// Lehnt das Geraet den Restore der Move-Zuweisung ab, bleibt das ohne
// Rueckmeldeweg (nur Log): die Zuweisung uebernimmt trotzdem den Zustand der
// Quelle, und der abgelehnte Restore wird nicht wiederholt.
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

// capture_all_writable() liest in einem dp_read alle RW-Punkte des Katalogs
// ausser den ausgeschlossenen Namen: die Namensliste umfasst genau
// (Anzahl RW - 2) Eintraege, keiner davon ausgeschlossen oder nicht RW. Der
// Guard wird per dismiss() entschaerft, damit sein Destruktor nicht
// zurueckschreibt.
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

// Lehnt das Geraet den Restore-Write ab, liefert restore() trotzdem ein
// Ergebnis (kein Error) mit applied() == false. Der Guard ist danach
// entschaerft, sein Destruktor versucht es also nicht erneut.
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

// Scheitert schon das Lesen der Baseline (hier: Manager ohne gebundenen
// Client), entsteht kein Guard; capture() reicht den Fehler der
// Leseoperation (Domaene Internal) unveraendert weiter.
TEST_CASE("baseline read failure propagates as the capture error")
{
    DatapointManager unbound;   // kein bind -> sync_wait meldet Internal
    auto guard = DatapointRestoreGuard::capture(unbound, {"Fon_Event_Label"});
    REQUIRE_FALSE(guard.has_value());
    CHECK(guard.error().domain == ErrorDomain::Internal);
}

// Regression: Liefert das Geraet nicht alle angefragten Punkte, entstand
// frueher stillschweigend eine unvollstaendige Baseline - der fehlende
// Punkt waere nie restauriert worden. Erwartet: capture() scheitert und
// nennt den fehlenden Datenpunkt.
TEST_CASE("capture fails when the device does not return every requested point")
{
    Harness h;
    h.device.erase("Fon_Max_Pressure");   // Geraet kennt/liefert den Punkt nicht

    auto guard = DatapointRestoreGuard::capture(
        h.manager, {"Fon_Min_Pressure", "Fon_Max_Pressure"});
    REQUIRE_FALSE(guard.has_value());
    CHECK(guard.error().datapoint == "Fon_Max_Pressure");
    CHECK(h.writes() == 0);
}
