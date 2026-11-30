// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// EventBus und Subscription: Zustellung je Typ, mehrere Abonnenten,
// Abmelden waehrend der Zustellung, Token-Semantik (RAII, Move, reset).
#include <catch2/catch_test_macros.hpp>

// Designated Initializers mit Default-Members sind hier Absicht.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <memory>

#include <fountainer/events.hpp>

using namespace fountainer;

// Je ein Abonnent pro Ereignistyp (Zustandswechsel, Heartbeat, Alert,
// OTA-Status, Fehlerbericht, Protokollwarnung, unbekannte Nachricht): jede
// Veroeffentlichung erreicht genau ihren Abonnenten, mit unveraenderten
// Nutzdaten und in der Reihenfolge des Veroeffentlichens.
TEST_CASE("every event type reaches its subscribers with the payload intact")
{
    EventBus bus;
    std::vector<std::string> seen;

    auto s1 = bus.on_connection_state([&](const ConnectionStateChange& c) {
        seen.push_back("state:" + std::string(to_string(c.previous)) + ">" + std::string(to_string(c.current)));
    });
    auto s2 = bus.on_heartbeat([&](const Heartbeat& h) { seen.push_back("hb:" + std::to_string(h.uptime_s)); });
    auto s3 = bus.on_device_alert([&](const DeviceAlert& a) { seen.push_back("alert:" + a.code); });
    auto s4 = bus.on_ota_status([&](const OtaStatus& o) { seen.push_back("ota:" + o.state); });
    auto s5 = bus.on_error_report([&](const ErrorReport& e) { seen.push_back("err:" + e.status); });
    auto s6 = bus.on_protocol_warning([&](const ProtocolWarning& w) { seen.push_back("warn:" + w.reason); });
    auto s7 = bus.on_unknown_message([&](std::string_view type, const nlohmann::json& m) {
        seen.push_back("unknown:" + std::string(type) + ":" + std::to_string(m.value("x", 0)));
    });

    ConnectionStateChange change;
    change.previous = ClientState::Resolving;
    change.current = ClientState::Ready;
    bus.publish(change);
    bus.publish(Heartbeat{.uptime_s = 99});
    bus.publish(DeviceAlert{.code = "overpressure"});
    bus.publish(OtaStatus{.state = "downloading"});
    bus.publish(ErrorReport{.status = "fault"});
    bus.publish(ProtocolWarning{.reason = "dropped"});
    bus.publish_unknown("future", {{"x", 7}});

    CHECK(seen == std::vector<std::string>{"state:resolving>ready", "hb:99", "alert:overpressure",
                                           "ota:downloading", "err:fault", "warn:dropped",
                                           "unknown:future:7"});
}

// Drei Abonnenten desselben Ereignisses werden in Anmeldereihenfolge
// gerufen; reset() auf dem mittleren Token entfernt nur diesen, die beiden
// anderen bleiben aktiv.
TEST_CASE("multiple subscribers are called in registration order and independently removed")
{
    EventBus bus;
    std::vector<int> order;
    auto a = bus.on_heartbeat([&](const Heartbeat&) { order.push_back(1); });
    auto b = bus.on_heartbeat([&](const Heartbeat&) { order.push_back(2); });
    auto c = bus.on_heartbeat([&](const Heartbeat&) { order.push_back(3); });

    bus.publish(Heartbeat{});
    CHECK(order == std::vector<int>{1, 2, 3});

    b.reset();
    order.clear();
    bus.publish(Heartbeat{});
    CHECK(order == std::vector<int>{1, 3});
    CHECK_FALSE(b.active());
    CHECK(a.active());
}

// Ein Abonnent meldet sich im eigenen Callback ab, waehrend der Bus gerade
// zustellt: der zweite Abonnent wird in derselben Runde trotzdem bedient,
// beim naechsten Ereignis kommt nur noch der zweite dran.
TEST_CASE("unsubscribing inside a callback is safe and takes effect next time")
{
    EventBus bus;
    int calls = 0;
    Subscription self;
    self = bus.on_heartbeat([&](const Heartbeat&) {
        calls++;
        self.reset();   // Abmelden waehrend der Zustellung
    });
    auto other = bus.on_heartbeat([&](const Heartbeat&) { calls += 10; });

    bus.publish(Heartbeat{});
    CHECK(calls == 11);
    bus.publish(Heartbeat{});
    CHECK(calls == 21);   // self kam nicht mehr dran
}

// Subscription als Besitz-Token: ein Default-Token ist inaktiv und sein
// reset() wirkungslos; Move uebertraegt das Abo und laesst die Quelle
// inaktiv zurueck; Move-Zuweisung meldet das bisherige Abo des Ziels ab;
// doppeltes reset() ist harmlos und beendet die Zustellung.
TEST_CASE("subscription token semantics: default, move, reset idempotent")
{
    EventBus bus;
    int calls = 0;

    Subscription empty;
    CHECK_FALSE(empty.active());
    empty.reset();   // no-op

    Subscription token = bus.on_heartbeat([&](const Heartbeat&) { calls++; });
    CHECK(token.active());

    Subscription moved(std::move(token));
    CHECK(moved.active());
    CHECK_FALSE(token.active());   // NOLINT(bugprone-use-after-move) — Absicht
    bus.publish(Heartbeat{});
    CHECK(calls == 1);

    // Move-Assignment meldet das bisherige Ziel ab.
    Subscription second = bus.on_heartbeat([&](const Heartbeat&) { calls += 100; });
    second = std::move(moved);
    bus.publish(Heartbeat{});
    CHECK(calls == 2);   // nur der verschobene Handler, der 100er ist weg

    second.reset();
    second.reset();
    bus.publish(Heartbeat{});
    CHECK(calls == 2);
}

// Verlaesst das Token seinen Scope, ist das Abo beendet (RAII): ein danach
// veroeffentlichtes Ereignis erreicht den Handler nicht mehr, und der Bus
// bleibt ohne Abonnenten benutzbar.
TEST_CASE("subscription going out of scope unsubscribes; bus outliving tokens is fine")
{
    EventBus bus;
    int calls = 0;
    {
        auto token = bus.on_device_alert([&](const DeviceAlert&) { calls++; });
        bus.publish(DeviceAlert{});
    }
    bus.publish(DeviceAlert{});
    CHECK(calls == 1);
}

// Regression: ein Subscription-Token, das den EventBus
// ueberlebt, griff bei reset() auf freigegebenen Speicher zu. Erwartet:
// reset() nach der Zerstoerung des Busses ist harmlos (ASan-Gate), das
// Token ist danach inaktiv.
TEST_CASE("an event subscription may outlive the bus")
{
    Subscription token;
    {
        auto bus = std::make_unique<EventBus>();
        token = bus->on_heartbeat([](const Heartbeat&) {});
        CHECK(token.active());
    }   // Bus stirbt vor dem Token
    token.reset();   // darf kein Use-after-free sein (ASan-Gate)
    CHECK_FALSE(token.active());
}

// Regression: Ein leerer Handler wurde angenommen und warf beim naechsten
// publish() std::bad_function_call - auf dem IO-Thread des Clients.
// Erwartet: das Abonnement ist wirkungslos, publish() laeuft durch und
// andere Abonnenten erhalten ihr Ereignis.
TEST_CASE("empty handlers are ignored instead of throwing on publish")
{
    EventBus bus;
    int beats = 0;
    auto empty = bus.on_heartbeat({});
    auto real = bus.on_heartbeat([&](const Heartbeat&) { ++beats; });
    auto empty_unknown = bus.on_unknown_message({});

    CHECK_NOTHROW(bus.publish(Heartbeat{.uptime_s = 1}));
    CHECK_NOTHROW(bus.publish_unknown("future", {{"x", 1}}));
    CHECK(beats == 1);
}
