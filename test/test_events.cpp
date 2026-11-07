// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// EventBus und Subscription: Zustellung je Typ, mehrere Abonnenten,
// Abmelden waehrend der Zustellung, Token-Semantik (RAII, Move, reset).
#include <catch2/catch_test_macros.hpp>

// Designated Initializers mit Default-Members sind hier Absicht.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <fountainer/events.hpp>

using namespace fountainer;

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

TEST_CASE("to_string(ClientState) covers every state")
{
    CHECK(to_string(ClientState::Disconnected) == "disconnected");
    CHECK(to_string(ClientState::Resolving) == "resolving");
    CHECK(to_string(ClientState::TcpConnecting) == "tcp_connecting");
    CHECK(to_string(ClientState::TlsHandshaking) == "tls_handshaking");
    CHECK(to_string(ClientState::WebSocketHandshaking) == "websocket_handshaking");
    CHECK(to_string(ClientState::FountainHandshaking) == "fountain_handshaking");
    CHECK(to_string(ClientState::Ready) == "ready");
    CHECK(to_string(ClientState::Reconnecting) == "reconnecting");
    CHECK(to_string(ClientState::Closing) == "closing");
}

TEST_CASE("Error::to_string carries domain, code and context")
{
    Error e = timeout_error("dp_read");
    e.datapoint = "Fon_Min_Pressure";
    const std::string text = e.to_string();
    CHECK(text.find("timeout") != std::string::npos);
    CHECK(text.find("dp_read") != std::string::npos);
    CHECK(e.retryable);

    CHECK(to_string(ErrorDomain::Authentication) == "authentication");
    CHECK(to_string(ErrorCode::ReplayDetected) == "replay_detected");
    CHECK_FALSE(config_error(ErrorCode::MissingCredentials, "x").retryable);
    CHECK(disconnected_error("op").domain == ErrorDomain::Disconnected);
    CHECK(cancelled_error("op").code == ErrorCode::Cancelled);
    CHECK(validation_error(ErrorCode::OutOfRange, "m", "Dp").datapoint == "Dp");
}
