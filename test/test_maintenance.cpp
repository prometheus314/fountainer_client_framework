// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// MaintenanceService/DiagnosticsService: Test-Kommandos nur nach expliziter
// Freigabe, Dauer in Sekunden als duration_steps, Network_Save-Varianten.
#include <catch2/catch_test_macros.hpp>

#include <fountainer/maintenance.hpp>

using namespace fountainer;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

struct Harness {
    DatapointManager manager;
    CommandService commands;
    MaintenanceService maintenance;
    std::vector<protocol::RequestSpec> requests;
    bool enabled = false;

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

TEST_CASE("non-positive durations are rejected before the network")
{
    Harness h;
    h.enabled = true;
    auto zero = h.maintenance.diagnostics().inject_watchdog_fault(0s);
    REQUIRE_FALSE(zero.has_value());
    CHECK(zero.error().code == ErrorCode::OutOfRange);
    auto negative = h.maintenance.diagnostics().force_poor_link(-3s);
    CHECK_FALSE(negative.has_value());
    CHECK(h.requests.empty());
}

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
