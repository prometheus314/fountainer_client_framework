// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// MaintenanceService/DiagnosticsService: Test-Kommandos nur nach expliziter
// Freigabe, Dauer in Sekunden als duration_steps, Network_Save-Varianten.
#include <catch2/catch_test_macros.hpp>

#include <fountainer/maintenance.hpp>

using namespace fountainer;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

// MaintenanceService an einem Fake-Submit, der jeden Request sofort
// beantwortet und in requests mitschreibt.
struct Harness {
    DatapointManager manager;
    CommandService commands;
    MaintenanceService maintenance;
    std::vector<protocol::RequestSpec> requests;
    // Freigabe der Test-/Diagnosekommandos, die der Service abfragt.
    bool enabled = false;

    // command wird als "applied" beantwortet, dp_write als "applied" mit dem
    // geschriebenen Network_Save-Wert im Feld network_save. Der Runner
    // fuehrt die Arbeit direkt im aufrufenden Thread aus.
    Harness()
    {
        auto submit = [this](protocol::RequestSpec spec, protocol::ResponseHandler handler) {
            requests.push_back(spec);
            if (spec.type == "command") {
                handler(json{{"type", "command_result"}, {"command", spec.body["command"]}, {"status", "applied"}});
            } else {
                handler(json{{"type", "dp_write_result"}, {"status", "applied"},
                             {"network_save", spec.body["dp"].value("Network_Save", 0)}});
            }
        };
        auto runner = [](std::function<void()> work) -> Status { work(); return ok(); };
        manager.bind(submit, runner);
        commands.bind(submit, runner);
        maintenance.bind(manager, commands, [this] { return enabled; });
    }
};

}  // namespace

// Ohne Freigabe werden wd_fault und link_fault mit InvalidState abgelehnt;
// die Meldung nennt das Kommando und die Option enable_test_commands, und
// es geht kein Request an das Geraet.
TEST_CASE("diagnostics commands are refused until explicitly enabled")
{
    Harness h;
    auto wd = h.maintenance.diagnostics().inject_watchdog_fault(5s);
    REQUIRE_FALSE(wd.has_value());
    CHECK(wd.error().code == ErrorCode::InvalidState);
    CHECK(wd.error().message.find("enable_test_commands") != std::string::npos);
    CHECK(wd.error().message.find("wd_fault") != std::string::npos);

    auto link = h.maintenance.diagnostics().force_poor_link(5s);
    REQUIRE_FALSE(link.has_value());
    CHECK(link.error().message.find("link_fault") != std::string::npos);
    CHECK(h.requests.empty());
}

// Mit Freigabe gehen wd_fault/link_fault als rohes command raus: die Dauer
// steht unveraendert in Sekunden in duration_steps (45 s -> 45, anders als
// die 30-s-Schritte von turn_on), ohne target_state und mit Prioritaet
// InteractiveControl.
TEST_CASE("enabled diagnostics send the raw command with the duration in seconds")
{
    Harness h;
    h.enabled = true;

    auto wd = h.maintenance.diagnostics().inject_watchdog_fault(45s);
    REQUIRE(wd.has_value());
    CHECK(wd->applied());
    CHECK(wd->command == "wd_fault");
    REQUIRE(h.requests.size() == 1);
    CHECK(h.requests[0].type == "command");
    CHECK(h.requests[0].body["command"] == "wd_fault");
    CHECK(h.requests[0].body["duration_steps"] == 45);   // Sekunden, keine 30-s-Schritte
    CHECK_FALSE(h.requests[0].body.contains("target_state"));
    CHECK(h.requests[0].priority == protocol::OperationPriority::InteractiveControl);

    auto link = h.maintenance.diagnostics().force_poor_link(120s);
    REQUIRE(link.has_value());
    CHECK(h.requests[1].body["command"] == "link_fault");
    CHECK(h.requests[1].body["duration_steps"] == 120);
}

// Trotz Freigabe: Dauer 0 scheitert mit OutOfRange, eine negative Dauer
// ebenfalls mit einem Fehler; in beiden Faellen wird nichts gesendet.
TEST_CASE("non-positive durations are rejected before the network")
{
    Harness h;
    h.enabled = true;
    auto zero = h.maintenance.diagnostics().inject_watchdog_fault(0s);
    REQUIRE_FALSE(zero.has_value());
    CHECK(zero.error().code == ErrorCode::OutOfRange);
    auto negative = h.maintenance.diagnostics().force_poor_link(-3s);
    REQUIRE_FALSE(negative.has_value());
    CHECK(negative.error().code == ErrorCode::OutOfRange);
    CHECK(h.requests.empty());
}

// persist_network_config schreibt Network_Save = 1 per dp_write; die
// Varianten von network_save_dangerous schreiben 2 (Reboot), 3
// (RestoreBackup) und 4 (TrialReboot). Das Ergebnis traegt jeweils den vom
// Geraet gemeldeten network_save-Wert.
TEST_CASE("network save variants write the Network_Save datapoint")
{
    Harness h;
    auto persisted = h.maintenance.persist_network_config();
    REQUIRE(persisted.has_value());
    CHECK(persisted->applied());
    CHECK(persisted->network_save == 1);
    REQUIRE(h.requests.size() == 1);
    CHECK(h.requests[0].type == "dp_write");
    CHECK(h.requests[0].body["dp"]["Network_Save"] == 1);

    CHECK(h.maintenance.network_save_dangerous(NetworkSaveAction::Reboot)->network_save == 2);
    CHECK(h.maintenance.network_save_dangerous(NetworkSaveAction::RestoreBackup)->network_save == 3);
    CHECK(h.maintenance.network_save_dangerous(NetworkSaveAction::TrialReboot)->network_save == 4);
    CHECK(h.requests.size() == 4);
}

// Ein MaintenanceService bzw. DiagnosticsService ohne bind() meldet einen
// Fehler der Domain Internal, statt einen Nullzeiger zu dereferenzieren.
TEST_CASE("unbound services report an internal error instead of crashing")
{
    MaintenanceService loose;
    auto save = loose.persist_network_config();
    REQUIRE_FALSE(save.has_value());
    CHECK(save.error().domain == ErrorDomain::Internal);

    DiagnosticsService diagnostics;
    auto wd = diagnostics.inject_watchdog_fault(1s);
    REQUIRE_FALSE(wd.has_value());
    CHECK(wd.error().domain == ErrorDomain::Internal);
}
