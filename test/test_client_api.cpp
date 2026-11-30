// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Tests der restlichen Client-Fassade ueber FakeTransport/FakeDevice:
// direkte Konstruktion + security()/set_transport_factory(), async_connect/
// async_disconnect, OTA-Policy, Builder-Varianten, Move, RawProtocol,
// Log-/Kommando-/Wartungsdienste durch die echte Session.
#include <catch2/catch_test_macros.hpp>

// Designated Initializers mit Default-Members sind hier Absicht.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <array>
#include <atomic>
#include <future>

#include <fountainer/client.hpp>
#include <fountainer/datapoints/generated.hpp>

#include "support/fake_transport.hpp"

using namespace fountainer;
using namespace fountainer::test;
using namespace std::chrono_literals;

namespace {

// HMAC-Schluessel (32 x 0x42) als Hex; identisch mit dem Default-Schluessel
// des FakeDevice, damit der Handshake-Proof verifiziert werden kann.
constexpr const char* kKeyHex = "4242424242424242424242424242424242424242424242424242424242424242";

// Optionen mit testtauglich kurzen Zeiten: Reconnect-Backoff 1 s .. 2 s ohne
// Jitter, 2 s Handshake- und Request-Timeout.
ClientOptions quick_options()
{
    ClientOptions options;
    options.reconnect.initial_delay = 1s;
    options.reconnect.max_delay = 2s;
    options.reconnect.jitter = false;
    options.handshake_timeout = 2000ms;
    options.default_request_timeout = 2000ms;
    return options;
}

// Baut per Builder einen (noch nicht verbundenen) Client mit HMAC und der
// Fake-Transport-Factory des gegebenen Netzes; ohne erwartete Geraete-ID.
Client build_client(FakeNetwork& net, ClientOptions options = quick_options())
{
    auto built = Client::builder(Endpoint{"fake"})
                     .with_hmac(*HmacCredentials::from_hex("1", kKeyHex))
                     .with_options(options)
                     .with_transport_factory(net.factory())
                     .build();
    REQUIRE(built.has_value());
    return std::move(*built);
}

// Zaehlt die OTA-Entscheidungen; antwortet immer "kein Update".
struct CountingPolicy final : protocol::OtaPolicy {
    std::atomic<int> checks{0};
    std::string last_version;
    protocol::OtaDecision check(const ConnectionInfo&, const protocol::OtaCheck& request) override
    {
        last_version = request.current_version;
        checks++;
        return protocol::NoUpdate{};
    }
};

// Liefert den ersten beim Geraet angekommenen Frame eines Typs.
std::optional<nlohmann::json> frame_of(FakeNetwork& net, std::string_view type)
{
    for (const auto& f : net.current_device()->received())
        if (f.value("type", "") == type) return f;
    return std::nullopt;
}

}  // namespace

// Client ohne Builder: frisch konstruiert ist er Disconnected ohne
// ConnectionInfo. connect() ohne Credentials scheitert mit
// MissingCredentials, bevor ueberhaupt gewaehlt wird. Nach set_hmac() und
// gesetzter Geraete-ID gelingt die Verbindung. Solange verbunden, sind die
// Sicherheitsparameter gesperrt (set_hmac schlaegt fehl), nach disconnect()
// wieder aenderbar.
TEST_CASE("directly constructed client is configured via security(), options() and set_transport_factory()")
{
    FakeNetwork net;
    Client client{Endpoint{"fake"}};
    CHECK(client.state() == ClientState::Disconnected);
    CHECK_FALSE(client.ready());
    CHECK_FALSE(client.connection_info().has_value());

    // Ohne Credentials scheitert connect() an der Konfiguration.
    client.set_transport_factory(net.factory());
    auto missing = client.connect();
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().code == ErrorCode::MissingCredentials);
    CHECK(net.dial_count() == 0);

    // Credentials, erwartete Identitaet und Optionen nachtraeglich setzen.
    REQUIRE(client.security().set_hmac(*HmacCredentials::from_hex("1", kKeyHex)).has_value());
    client.security().set_expected_device_id("esp32-test");
    client.options() = quick_options();
    CHECK(client.options().handshake_timeout == 2000ms);

    auto info = client.connect();
    REQUIRE(info.has_value());
    CHECK(info->device_id == "esp32-test");
    CHECK(client.ready());
    CHECK(client.state() == ClientState::Ready);
    REQUIRE(client.connection_info().has_value());
    CHECK(client.connection_info()->firmware_version == "9.9.9");

    // Verbunden: Sicherheitsparameter gesperrt; nach disconnect() wieder frei.
    CHECK(client.security().locked());
    CHECK_FALSE(client.security().set_hmac(*HmacCredentials::from_hex("1", kKeyHex)).has_value());
    REQUIRE(client.disconnect().has_value());
    CHECK(client.state() == ClientState::Disconnected);
    CHECK_FALSE(client.security().locked());
}

// Die asynchronen Varianten melden ueber ihre Completion: async_connect
// liefert die ConnectionInfo, sobald der Client Ready ist; async_disconnect
// ruft die Completion erst, wenn der Transport tatsaechlich geschlossen ist.
// Eine leere Completion und ein disconnect() im getrennten Zustand sind
// zulaessig.
TEST_CASE("async_connect and async_disconnect report through their completions")
{
    FakeNetwork net;
    Client client = build_client(net);

    std::promise<Result<ConnectionInfo>> connected;
    client.async_connect([&](Result<ConnectionInfo> r) { connected.set_value(std::move(r)); });
    auto cf = connected.get_future();
    REQUIRE(cf.wait_for(5s) == std::future_status::ready);
    auto info = cf.get();
    REQUIRE(info.has_value());
    CHECK(info->device_id == "esp32-test");
    CHECK(client.ready());

    auto transport = net.current_transport();
    std::promise<Result<void>> disconnected;
    client.async_disconnect([&](Result<void> r) { disconnected.set_value(std::move(r)); });
    auto df = disconnected.get_future();
    REQUIRE(df.wait_for(5s) == std::future_status::ready);
    CHECK(df.get().has_value());
    // Completion kommt erst, wenn die Verbindung wirklich zu ist.
    CHECK(client.state() == ClientState::Disconnected);
    CHECK_FALSE(transport->is_open());

    // Ohne Completion erlaubt, und disconnect() im Ruhezustand ist ein No-op.
    client.async_disconnect(nullptr);
    CHECK(client.disconnect().has_value());
}

// Blockierende Aufrufe (connect(), disconnect(), ein Datenpunkt-Read)
// duerfen nicht aus einem Event-Callback (IO-Thread) gerufen werden, weil
// sie auf diesen Thread warten wuerden. Alle drei liefern dort sofort
// InvalidState statt zu verklemmen, die Verbindung bleibt Ready.
TEST_CASE("blocking calls on the IO thread are refused instead of deadlocking")
{
    FakeNetwork net;
    Client client = build_client(net);
    REQUIRE(client.connect().has_value());

    std::promise<std::array<Error, 3>> seen;
    auto token = client.events().on_heartbeat([&](const Heartbeat&) {
        auto c = client.connect();
        auto d = client.disconnect();
        auto r = client.datapoints().read(dp::System_Uptime);
        seen.set_value({c ? Error{} : c.error(), d ? Error{} : d.error(), r ? Error{} : r.error()});
    });
    net.current_device()->push("heartbeat", {{"uptime_s", 1}, {"fw_version", "9.9.9"}, {"fault_active", false}});
    auto future = seen.get_future();
    REQUIRE(future.wait_for(3s) == std::future_status::ready);
    const auto [c, d, r] = future.get();
    CHECK(c.code == ErrorCode::InvalidState);
    CHECK(d.code == ErrorCode::InvalidState);
    CHECK(r.code == ErrorCode::InvalidState);
    CHECK(client.ready());
}

// Die OTA-Policy wird beim Handshake genau einmal mit der Firmware-Version
// aus dem ota_check des Geraets befragt; ihre Antwort NoUpdate geht als
// ota_none an das Geraet. Geprueft fuer beide Wege, die Policy zu setzen
// (Builder und Setter am fertigen Client).
TEST_CASE("OTA policy from set_ota_policy() and with_ota_policy() decides the proof answer")
{
    FakeNetwork net;
    auto policy = std::make_shared<CountingPolicy>();

    SECTION("builder")
    {
        auto built = Client::builder(Endpoint{"fake"})
                         .with_hmac(*HmacCredentials::from_hex("1", kKeyHex))
                         .with_ota_policy(policy)
                         .with_transport_factory(net.factory())
                         .build();
        REQUIRE(built.has_value());
        REQUIRE(built->connect().has_value());
    }
    SECTION("setter")
    {
        Client client = build_client(net);
        client.set_ota_policy(policy);
        REQUIRE(client.connect().has_value());
    }
    // Gemeinsame Erwartung beider SECTIONs.
    CHECK(policy->checks == 1);
    CHECK(policy->last_version == "9.9.9");
    CHECK(frame_of(net, "ota_none").has_value());
}

// Builder-Varianten: with_tls mit nicht vorhandenen Dateien laesst build()
// mit FileNotReadable scheitern, ein leerer Credential-Provider mit
// MissingCredentials. Ein gueltiger Provider ersetzt with_hmac (Verbindung
// gelingt), und with_reconnect({.enabled = false}) landet in den Optionen
// (die Wirkung prueft "disabled reconnect ..." in test_client_reconnect).
TEST_CASE("builder: with_tls validates files, with_credential_provider and with_reconnect are applied")
{
    FakeNetwork net;

    // Fehlerfaelle: unlesbare TLS-Dateien, Provider = nullptr.
    auto bad_tls = Client::builder(Endpoint{"192.0.2.10"})
                       .with_tls(TlsCredentials::mutual_tls("/nonexistent/ca.pem", "/nonexistent/c.pem",
                                                            "/nonexistent/k.pem"))
                       .with_hmac(*HmacCredentials::from_hex("1", kKeyHex))
                       .build();
    REQUIRE_FALSE(bad_tls.has_value());
    CHECK(bad_tls.error().code == ErrorCode::FileNotReadable);

    auto null_provider = Client::builder(Endpoint{"fake"})
                             .with_credential_provider(nullptr)
                             .with_transport_factory(net.factory())
                             .build();
    REQUIRE_FALSE(null_provider.has_value());
    CHECK(null_provider.error().code == ErrorCode::MissingCredentials);

    // Gutfall: eigener Provider (gleicher Schluessel wie das FakeDevice)
    // und abgeschalteter Reconnect.
    auto provider = std::make_shared<FixedCredentialProvider>(
        "1", HmacKey(std::vector<std::uint8_t>(32, 0x42)), "esp32-test");
    auto built = Client::builder(Endpoint{"fake"})
                     .with_credential_provider(provider)
                     .with_reconnect({.enabled = false})
                     .with_transport_factory(net.factory())
                     .build();
    REQUIRE(built.has_value());
    Client client = std::move(*built);
    CHECK_FALSE(client.options().reconnect.enabled);
    REQUIRE(client.connect().has_value());
}

// Ein verbundener Client bleibt nach Move-Konstruktion und nach
// Move-Zuweisung (in einen anderen, unverbundenen Client) Ready, und ueber
// das Zielobjekt lassen sich weiterhin Datenpunkte lesen.
TEST_CASE("client move construction and move assignment keep the connection")
{
    FakeNetwork net;
    Client first = build_client(net);
    REQUIRE(first.connect().has_value());

    Client second(std::move(first));
    CHECK(second.ready());

    Client third{Endpoint{"unused"}};
    third = std::move(second);
    CHECK(third.ready());
    net.device_options.values["System_Uptime"] = 99;
    auto uptime = third.datapoints().read(dp::System_Uptime);
    REQUIRE(uptime.has_value());
}

// Rohzugriff auf das Protokoll: async_request liefert die Antwort des
// Geraets (dp_report) an die Completion; send() schickt eine Nachricht ohne
// Antwort ab, die beim Geraet mit Inhalt und Signatur ankommt; ein Request
// mit unbekanntem Typ ergibt einen Fehlerwert.
TEST_CASE("raw(): async_request completes with the response, send() is fire-and-forget")
{
    FakeNetwork net;
    Client client = build_client(net);
    REQUIRE(client.connect().has_value());

    // async_request: Antwort kommt ueber die Completion.
    std::promise<Result<nlohmann::json>> reply;
    client.raw().async_request({.type = "dp_read", .body = {{"names", {"System_Uptime"}}}},
                               [&](Result<nlohmann::json> r) { reply.set_value(std::move(r)); });
    auto future = reply.get_future();
    REQUIRE(future.wait_for(3s) == std::future_status::ready);
    auto response = future.get();
    REQUIRE(response.has_value());
    CHECK((*response)["type"] == "dp_report");
    CHECK((*response)["dp"].contains("System_Uptime"));

    // send(): keine Antwort erwartet, nur Ankunft beim Geraet pruefen.
    client.raw().send("ota_cancel", {{"reason", "raw-test"}});
    REQUIRE(eventually([&] { return frame_of(net, "ota_cancel").has_value(); }));
    const auto cancel = *frame_of(net, "ota_cancel");
    CHECK(cancel["reason"] == "raw-test");
    CHECK(cancel.contains("auth"));   // ota_cancel ist Control -> signiert

    // Unbekannter Typ: Fehler als Wert, kein Absturz.
    auto unknown = client.raw().request({.type = "no_such_type"});
    REQUIRE_FALSE(unknown.has_value());
}

// Regression: send() mit einem Typ, den die Nachrichtentabelle nicht kennt,
// liess frueher build_message() auf dem IO-Thread werfen (std::terminate).
// Erwartet: die Nachricht wird verworfen, beim Geraet kommt nichts an und
// der Client arbeitet danach normal weiter. Ein ungebundenes RawProtocol
// verwirft send() ebenfalls, statt eine leere std::function zu rufen.
TEST_CASE("raw().send() drops unknown message types instead of crashing")
{
    FakeNetwork net;
    Client client = build_client(net);
    REQUIRE(client.connect().has_value());

    client.raw().send("no_such_type", {{"x", 1}});

    // Ein Read danach laeuft ueber denselben IO-Thread: kommt er an, hat
    // der Thread die unbekannte Nachricht ueberlebt.
    auto uptime = client.datapoints().read(dp::System_Uptime);
    REQUIRE(uptime.has_value());
    CHECK_FALSE(frame_of(net, "no_such_type").has_value());

    RawProtocol unbound;
    CHECK_NOTHROW(unbound.send("ota_cancel", {}));
}

// Regression: Scheitert schon das Erzeugen des Transports (hier: die
// Factory liefert keinen Dialer), blieb die Sicherheitskonfiguration
// frueher gesperrt, obwohl nie eine Verbindung bestand. Erwartet: connect()
// meldet den Fehler, der Client ist Disconnected und set_hmac() geht wieder.
TEST_CASE("a failed dialer creation leaves the security configuration unlocked")
{
    auto built = Client::builder(Endpoint{"fake"})
                     .with_hmac(*HmacCredentials::from_hex("1", kKeyHex))
                     .with_options(quick_options())
                     .with_transport_factory(
                         [](transport::PostFn) -> std::shared_ptr<transport::ITransportDialer> {
                             return nullptr;
                         })
                     .build();
    REQUIRE(built.has_value());
    Client client = std::move(*built);

    auto connected = client.connect();
    REQUIRE_FALSE(connected.has_value());
    CHECK(connected.error().code == ErrorCode::Internal);
    CHECK(client.state() == ClientState::Disconnected);

    auto status = client.security().set_hmac(*HmacCredentials::from_hex("1", kKeyHex));
    CHECK(status.has_value());
}

// with_reconnect() gilt unabhaengig von der Aufrufreihenfolge: ein spaeteres
// with_options() ersetzt die uebrigen Optionen, nicht die Reconnect-Policy.
TEST_CASE("builder: with_reconnect survives a later with_options")
{
    FakeNetwork net;
    ClientOptions options = quick_options();
    options.reconnect.enabled = true;
    auto built = Client::builder(Endpoint{"fake"})
                     .with_hmac(*HmacCredentials::from_hex("1", kKeyHex))
                     .with_reconnect({.enabled = false})
                     .with_options(options)
                     .with_transport_factory(net.factory())
                     .build();
    REQUIRE(built.has_value());
    CHECK_FALSE(built->options().reconnect.enabled);
    // Die uebrigen Optionen stammen aus with_options().
    CHECK(built->options().handshake_timeout == options.handshake_timeout);
}

// Ein default-konstruiertes RawProtocol ohne Client dahinter darf nicht
// abstuerzen: request() liefert den Fehlercode Internal.
TEST_CASE("an unbound RawProtocol reports an internal error from request()")
{
    RawProtocol raw;
    auto result = raw.request({.type = "dp_read"});
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().code == ErrorCode::Internal);
}

// Log-Dienst ueber die echte Session: read() uebersetzt die Abfrage in die
// Felder des log_read-Frames (since_seq, min_level, max_records) und liefert
// den Batch des Geraets; read_previous()/read_all() funktionieren mit leerem
// Log; ack_previous() (sync und async) sendet log_ack_prev mit der boot_id;
// clear_runtime() und flush() schreiben Log_Command = 1 bzw. 3.
TEST_CASE("log services run through the client session")
{
    FakeNetwork net;
    Client client = build_client(net);
    REQUIRE(client.connect().has_value());

    // Lesen mit Filter: Abbildung auf die Felder des log_read-Frames.
    auto batch = client.logs().read({.since_sequence = 5, .minimum_level = LogLevel::Warning, .max_records = 10});
    REQUIRE(batch.has_value());
    CHECK(batch->boot_id == 11);
    const auto request = *frame_of(net, "log_read");
    CHECK(request["since_seq"] == 5);
    CHECK(request["min_level"] == 2);
    CHECK(request["max_records"] == 10);

    auto previous = client.logs().read_previous();
    REQUIRE(previous.has_value());
    auto all = client.logs().read_all();
    REQUIRE(all.has_value());
    CHECK(all->empty());

    // Quittieren des Vorgaenger-Logs, blockierend und asynchron.
    auto ack = client.logs().ack_previous(11);
    REQUIRE(ack.has_value());
    CHECK(ack->ok);
    CHECK((*frame_of(net, "log_ack_prev"))["boot_id"] == 11);

    std::promise<Result<LogAckResult>> async_ack;
    client.logs().async_ack_previous(12, [&](Result<LogAckResult> r) { async_ack.set_value(std::move(r)); });
    auto af = async_ack.get_future();
    REQUIRE(af.wait_for(3s) == std::future_status::ready);
    CHECK(af.get()->ok);

    // Log-Kommandos laufen als dp_write auf den Datenpunkt Log_Command.
    REQUIRE(client.logs().clear_runtime().has_value());
    REQUIRE(client.logs().flush().has_value());
    std::vector<int> log_commands;
    for (const auto& f : net.current_device()->received())
        if (f["type"] == "dp_write" && f["dp"].contains("Log_Command")) log_commands.push_back(f["dp"]["Log_Command"]);
    CHECK(log_commands == std::vector<int>{1, 3});
}

// Kommando-Dienst ueber die echte Session: restart_pump() und reboot()
// senden die Kommandos "restart" bzw. "reboot", die async-Varianten melden
// ueber ihre Completion, raw() reicht Zielzustand bzw. duration_steps
// unveraendert durch. Ein leerer Kommandoname wird lokal mit
// ConstraintViolation abgelehnt. Alle command-Frames muessen signiert sein.
TEST_CASE("command service: restart, reboot, async variants and raw commands through the client")
{
    FakeNetwork net;
    Client client = build_client(net);
    REQUIRE(client.connect().has_value());

    // Benannte Kommandos, blockierend.
    auto restart = client.commands().restart_pump();
    REQUIRE(restart.has_value());
    CHECK(restart->applied());
    CHECK(restart->command == "restart");

    auto reboot = client.commands().reboot();
    REQUIRE(reboot.has_value());
    CHECK(reboot->command == "reboot");

    // Asynchrone Varianten (benannt und roh mit Zielzustand "Auto").
    std::promise<Result<CommandResult>> async_restart;
    client.commands().async_restart_pump([&](Result<CommandResult> r) { async_restart.set_value(std::move(r)); });
    auto rf = async_restart.get_future();
    REQUIRE(rf.wait_for(3s) == std::future_status::ready);
    CHECK(rf.get()->applied());

    std::promise<Result<CommandResult>> async_raw;
    client.commands().async_raw("set_state", std::string("Auto"), std::nullopt,
                                protocol::OperationPriority::InteractiveControl,
                                [&](Result<CommandResult> r) { async_raw.set_value(std::move(r)); });
    auto arf = async_raw.get_future();
    REQUIRE(arf.wait_for(3s) == std::future_status::ready);
    CHECK(arf.get()->applied());

    // Rohes Kommando mit duration_steps, danach der ungueltige leere Name.
    auto raw = client.commands().raw("turn_on_duration", std::nullopt, 4u);
    REQUIRE(raw.has_value());
    CHECK(raw->command == "turn_on_duration");

    auto empty = client.commands().raw("", std::nullopt, std::nullopt);
    REQUIRE_FALSE(empty.has_value());
    CHECK(empty.error().code == ErrorCode::ConstraintViolation);

    // Beim Geraet angekommen: jeder command-Frame signiert, target_state
    // und duration_steps der Raw-Kommandos enthalten.
    bool saw_auto = false, saw_steps = false;
    for (const auto& f : net.current_device()->received()) {
        if (f["type"] != "command") continue;
        CHECK(f.contains("auth"));
        if (f.value("target_state", "") == "Auto") saw_auto = true;
        if (f.value("duration_steps", 0) == 4) saw_steps = true;
    }
    CHECK(saw_auto);
    CHECK(saw_steps);
}

// Wartungsdienst: persist_network_config() schreibt Network_Save = 1. Das
// Diagnosekommando force_poor_link() wird ohne enable_test_commands lokal
// abgelehnt; nach dem Setzen der Option bei bestehender Verbindung wird es
// sofort als Kommando "link_fault" gesendet.
TEST_CASE("maintenance service through the client honours enable_test_commands")
{
    FakeNetwork net;
    Client client = build_client(net);
    REQUIRE(client.connect().has_value());

    auto persisted = client.maintenance().persist_network_config();
    REQUIRE(persisted.has_value());
    CHECK(persisted->applied());
    CHECK((*frame_of(net, "dp_write"))["dp"]["Network_Save"] == 1);

    auto refused = client.maintenance().diagnostics().force_poor_link(30s);
    REQUIRE_FALSE(refused.has_value());

    client.options().enable_test_commands = true;
    auto allowed = client.maintenance().diagnostics().force_poor_link(30s);
    REQUIRE(allowed.has_value());
    CHECK(allowed->command == "link_fault");
}

// metrics() ist vor dem ersten connect() aufrufbar und liefert Nullen; nach
// einem beantworteten Read zaehlen submitted und completed mindestens 1.
TEST_CASE("metrics() is empty without a session and counts requests with one")
{
    FakeNetwork net;
    Client client = build_client(net);
    const auto idle = client.metrics();
    CHECK(idle.submitted == 0);
    CHECK(idle.in_flight == 0);

    REQUIRE(client.connect().has_value());
    REQUIRE(client.datapoints().read(dp::System_Uptime).has_value());
    const auto busy = client.metrics();
    CHECK(busy.submitted >= 1);
    CHECK(busy.completed >= 1);
}

// Ein Read auf einem nie verbundenen Client schlaegt sofort mit NotConnected
// fehl, statt zu blockieren oder in einen Timeout zu laufen.
TEST_CASE("requests while disconnected fail with NotConnected")
{
    FakeNetwork net;
    Client client = build_client(net);
    auto read = client.datapoints().read(dp::System_Uptime);
    REQUIRE_FALSE(read.has_value());
    CHECK(read.error().code == ErrorCode::NotConnected);
}

// Regression: Nach einem disconnect() meldete ein connect() mit
// unvollstaendiger Konfiguration "cancelled" statt des eigentlichen
// Konfigurationsfehlers, weil das Trenn-Merkmal noch gesetzt war.
TEST_CASE("connect after disconnect reports the configuration error, not cancelled")
{
    Client client{Endpoint{"192.0.2.1"}};
    REQUIRE(client.disconnect().has_value());

    auto result = client.connect();
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().code == ErrorCode::MissingCredentials);
}

// Regression: async_request() auf einem ungebundenen RawProtocol warf
// std::bad_function_call. Erwartet: der Handler erhaelt einen Fehler.
TEST_CASE("raw async_request without a bound client fails through the handler")
{
    RawProtocol unbound;
    std::optional<Error> seen;
    protocol::RequestSpec spec;
    spec.type = "dp_read";
    REQUIRE_NOTHROW(unbound.async_request(
        spec, [&](Result<nlohmann::json> r) { if (!r) seen = r.error(); }));
    REQUIRE(seen.has_value());
    CHECK(seen->code == ErrorCode::InvalidState);
}
