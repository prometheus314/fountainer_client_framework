// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// ControllerSession-Fehlerpfade und Randfaelle, die test_controller_session
// nicht abdeckt: protocol_mismatch, fehlende Auth-Schemes/KIDs, ohne
// Credential-Provider, Muell im Handshake vs. im Betrieb, Replay im Proof,
// Proof mit anderem Typ, Request vor RUNNING, Framegroesse, Sendefehler,
// OTA-Angebot, abort-Idempotenz, Event-Parsing, Zaehler. Dazu die Robustheit
// gegen gueltiges JSON mit falsch typisierten Feldern: aus on_text() darf
// keine Exception entkommen (sie wuerde den IO-Thread des Clients beenden),
// und Dienste muessen auch bei kaputten Antwortfeldern ihre Completion
// liefern.
#include <catch2/catch_test_macros.hpp>

// Designated Initializers mit Default-Members sind hier Absicht.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <fountainer/commands.hpp>
#include <fountainer/datapoints/manager.hpp>
#include <fountainer/logs.hpp>
#include <fountainer/protocol/envelope.hpp>
#include <fountainer/protocol/session.hpp>

using namespace fountainer;
using namespace fountainer::protocol;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

// Test-Harness: ControllerSession mit Fake-Sende-/Close-Funktion und
// stellbarer Uhr. Zeichnet gesendete Frames, Close-Codes und alle
// Callback-Ereignisse auf und spielt die Geraeteseite (hello, signierte
// c2s-Frames).
struct Harness {
    std::vector<json> sent;
    std::vector<std::pair<std::uint16_t, std::string>> closes;
    std::optional<ConnectionInfo> ready;
    std::vector<Error> failures;
    std::vector<json> reports;
    std::vector<ProtocolWarning> warnings;
    std::vector<Heartbeat> heartbeats;
    std::vector<DeviceAlert> alerts;
    std::vector<OtaStatus> ota;
    std::vector<ErrorReport> error_reports;
    std::vector<std::string> unknown;
    // false = die Sendefunktion meldet einen Fehler (nichts wird gesendet).
    bool send_ok = true;

    // Stellbare Uhr der Session.
    TimePoint now = Clock::now();
    // Geraeteseite: Auth-Kontext und c2s-Sequenzzaehler zum Signieren.
    AuthContext device_ctx;
    std::int64_t device_seq = 0;
    std::unique_ptr<ControllerSession> session;

    // Baut die Session mit Fake-Send/Close/Uhr und haengt alle Callbacks an
    // die Aufzeichnungsfelder.
    explicit Harness(ControllerSessionConfig config = default_config())
    {
        session = std::make_unique<ControllerSession>(
            std::move(config),
            [this](std::string frame) {
                if (!send_ok) return false;
                sent.push_back(json::parse(frame));
                return true;
            },
            [this](std::uint16_t code, std::string reason) { closes.emplace_back(code, std::move(reason)); },
            [this] { return now; });
        ControllerSession::Callbacks cb;
        cb.on_ready = [this](const ConnectionInfo& info) { ready = info; };
        cb.on_failed = [this](Error e) { failures.push_back(std::move(e)); };
        cb.on_dp_report = [this](const json& dp, std::optional<std::uint32_t>) { reports.push_back(dp); };
        cb.on_warning = [this](const ProtocolWarning& w) { warnings.push_back(w); };
        cb.on_heartbeat = [this](const Heartbeat& h) { heartbeats.push_back(h); };
        cb.on_device_alert = [this](const DeviceAlert& a) { alerts.push_back(a); };
        cb.on_ota_status = [this](const OtaStatus& s) { ota.push_back(s); };
        cb.on_error_report = [this](const ErrorReport& r) { error_reports.push_back(r); };
        cb.on_unknown = [this](std::string_view type, const json&) { unknown.emplace_back(type); };
        session->set_callbacks(std::move(cb));
    }

    // Standardkonfiguration: fester Schluessel (32 x 0x42) unter kid "1",
    // keine Bindung an eine Geraete-ID.
    static ControllerSessionConfig default_config()
    {
        ControllerSessionConfig config;
        config.credentials = std::make_shared<FixedCredentialProvider>("1", HmacKey{std::vector<std::uint8_t>(32, 0x42)});
        config.kid = "1";
        return config;
    }

    // hello-Frame des Geraets (esp32-test, Protokoll 2, hmac-sha256, kid "1");
    // overrides ersetzt oder ergaenzt einzelne Body-Felder.
    static json hello(json overrides = json::object())
    {
        json body = {{"device_id", "esp32-test"}, {"protocol_version", 2}, {"fw_version", "9.9.9"},
                     {"hw_rev", "0.10.0"}, {"boot_reason", "power_on"},
                     {"auth_schemes", {"hmac-sha256"}}, {"auth_kids", {"1"}},
                     {"client_nonce", "Q0xJRU5UX05PTkNFXzEyMzQ1Ng=="}};
        for (auto& [k, v] : overrides.items()) body[k] = v;
        return build_message("hello", body, "hello-1", "", 1000);
    }

    // Transport oeffnen und das hello (ggf. mit overrides) einspielen.
    void open_and_hello(json overrides = json::object())
    {
        session->on_transport_open();
        session->on_text(hello(std::move(overrides)).dump());
    }

    // Prueft, dass zuletzt ein akzeptierendes hello_ack gesendet wurde, und
    // baut mit dessen server_nonce den Auth-Kontext der Geraeteseite.
    void setup_device_ctx()
    {
        REQUIRE(!sent.empty());
        const json& ack = sent.back();
        REQUIRE(ack["type"] == "hello_ack");
        REQUIRE(ack["accepted"] == true);
        device_ctx = AuthContext{std::vector<std::uint8_t>(32, 0x42), "1", "esp32-test",
                                 ack["server_nonce"].get<std::string>(), "Q0xJRU5UX05PTkNFXzEyMzQ1Ng=="};
    }

    // Vom Geraet signierter c2s-Frame. seq < 0 nimmt den naechsten
    // Zaehlerwert, sonst genau die angegebene Sequenz (fuer Replay-Tests).
    json signed_msg(std::string_view type, const json& body, const std::string& msg_id, std::int64_t seq = -1)
    {
        json m = build_message(type, body, msg_id, "", 2000);
        sign(m, device_ctx, seq < 0 ? ++device_seq : seq, Direction::C2s);
        return m;
    }

    // Kompletter Handshake: hello, hello_ack, signierter ota_check als Proof;
    // danach muss die Session RUNNING sein.
    void run_to_running()
    {
        open_and_hello();
        setup_device_ctx();
        session->on_text(signed_msg("ota_check", {{"current_version", "9.9.9"}, {"hw_rev", "0.10.0"}}, "chk-1").dump());
        REQUIRE(session->running());
    }
};

// OTA-Policy, die immer ein Update auf 9.9.10 anbietet und sich merkt, mit
// welchen Geraete- und ota_check-Daten sie gefragt wurde.
class OfferPolicy final : public OtaPolicy {
public:
    OtaCheck last_check;
    ConnectionInfo last_info;
    OtaDecision check(const ConnectionInfo& device, const OtaCheck& request) override
    {
        last_info = device;
        last_check = request;
        return OtaAvailable{"9.9.10", "https://host:8080/fountain-9.9.10.bin", std::string(64, 'a'), 123456};
    }
};

}  // namespace

// Das Geraet antwortet im Zustand AwaitHello mit protocol_mismatch statt
// hello: erwartet werden genau ein on_failed mit ProtocolMismatch,
// Close-Code 4000 und der Zustand Closed.
TEST_CASE("protocol_mismatch from the device aborts with ProtocolMismatch")
{
    Harness h;
    h.session->on_transport_open();
    h.session->on_text(build_message("protocol_mismatch", {{"supported", {3}}}, "", "", 1).dump());
    REQUIRE(h.failures.size() == 1);
    CHECK(h.failures[0].code == ErrorCode::ProtocolMismatch);
    CHECK(h.closes.back().first == 4000);
    CHECK(h.session->state() == SessionState::Closed);
}

// hello bietet nur das Schema "none" an: die Session muss mit hello_ack
// accepted=false/reason=auth_required (in_reply_to = msg_id des hello)
// antworten, mit 4004 schliessen und einen Authentication-Fehler melden.
TEST_CASE("hello without our auth scheme is answered accepted=false/auth_required and closed 4004")
{
    Harness h;
    h.open_and_hello({{"auth_schemes", {"none"}}});
    REQUIRE(!h.sent.empty());
    CHECK(h.sent.back()["type"] == "hello_ack");
    CHECK(h.sent.back()["accepted"] == false);
    CHECK(h.sent.back()["reason"] == "auth_required");
    CHECK(h.sent.back()["in_reply_to"] == "hello-1");
    CHECK(h.closes.back().first == 4004);
    CHECK(h.failures.back().domain == ErrorDomain::Authentication);
}

// hello bietet nur KIDs ("7", "8") an, die der CredentialProvider nicht
// kennt: hello_ack mit accepted=false, on_failed liefert UnknownKeyId.
TEST_CASE("hello offering only unknown kids is rejected with UnknownKeyId")
{
    Harness h;
    h.open_and_hello({{"auth_kids", {"7", "8"}}});
    CHECK(h.sent.back()["accepted"] == false);
    CHECK(h.failures.back().code == ErrorCode::UnknownKeyId);
}

// auth_kids enthaelt einen unbekannten, einen falsch typisierten und danach
// den bekannten Eintrag: gewaehlt wird der erste aufloesbare ("1"). Geprueft
// werden ausserdem die Auth-Felder des hello_ack und der Wechsel nach
// AwaitProof.
TEST_CASE("unknown and mistyped kids are skipped until a resolvable one")
{
    Harness h;
    h.open_and_hello({{"auth_kids", {"9", 42, "1", "2"}}});   // 42 ist kein String -> ignoriert
    CHECK(h.sent.back()["accepted"] == true);
    CHECK(h.sent.back()["auth_kid"] == "1");
    CHECK(h.sent.back()["auth_scheme"] == "hmac-sha256");
    CHECK(h.sent.back()["auth_scope"] == "control");
    CHECK(h.sent.back()["supported_protocols"] == json({1, 2}));
    CHECK(h.session->state() == SessionState::AwaitProof);
}

// Konfiguration ohne CredentialProvider: ein sonst gueltiges hello wird mit
// accepted=false abgelehnt und on_failed liefert MissingCredentials.
TEST_CASE("without a credential provider the handshake fails with MissingCredentials")
{
    ControllerSessionConfig config;
    config.credentials = nullptr;
    Harness h(std::move(config));
    h.open_and_hello();
    CHECK(h.sent.back()["accepted"] == false);
    CHECK(h.failures.back().code == ErrorCode::MissingCredentials);
}

// Die Geraete-ID weicht von expected_device_id ab UND das Auth-Schema passt
// nicht: gemeldet wird der Identitaetsfehler (reason unknown_device,
// AuthRejected), nicht auth_required.
TEST_CASE("expected device mismatch is reported before auth problems")
{
    auto config = Harness::default_config();
    config.expected_device_id = "esp32-prod";
    Harness h(std::move(config));
    h.open_and_hello({{"auth_schemes", {"none"}}});   // auch Auth waere kaputt
    CHECK(h.sent.back()["reason"] == "unknown_device");
    CHECK(h.failures.back().code == ErrorCode::AuthRejected);
}

// Text, der kein JSON-Objekt ist: vor RUNNING beendet er die Session
// (MalformedMessage, Close 4000), im Betrieb wird jeder solche Frame nur
// verworfen und als Warnung gemeldet, die Session bleibt RUNNING.
TEST_CASE("garbage during the handshake is fatal, during RUNNING only a warning")
{
    // Phase 1: Muell als erster Frame im Handshake ist fatal.
    Harness h;
    h.session->on_transport_open();
    h.session->on_text("this is not json");
    CHECK(h.failures.back().code == ErrorCode::MalformedMessage);
    CHECK(h.closes.back().first == 4000);

    // Phase 2: im Betrieb ergibt jeder kaputte Frame genau eine Warnung.
    Harness running;
    running.run_to_running();
    running.session->on_text("[1,2,3]");   // JSON, aber kein Objekt
    running.session->on_text("{broken");
    CHECK(running.session->running());
    CHECK(running.warnings.size() == 2);
    CHECK(running.failures.empty());
}

// hello nur mit auth_schemes und auth_kids (ohne device_id, Versionen,
// Nonce, msg_id): der Handshake wird trotzdem akzeptiert; die fehlenden
// Angaben bleiben in ConnectionInfo leer bzw. 0.
TEST_CASE("hello with missing optional fields still negotiates")
{
    Harness h;
    h.session->on_transport_open();
    h.session->on_text(build_message("hello", {{"auth_schemes", {"hmac-sha256"}}, {"auth_kids", {"1"}}}, "", "", 1).dump());
    CHECK(h.sent.back()["accepted"] == true);
    CHECK(h.session->info().device_id.empty());
    CHECK(h.session->info().protocol_version == 0);
}

// Proof mit gueltiger Signatur, aber Sequenz 0: der Anti-Replay-Zaehler
// startet bei 0 und verlangt streng groessere Werte, also Abbruch mit
// ReplayDetected und Close 4004.
TEST_CASE("replayed session proof is rejected with ReplayDetected")
{
    Harness h;
    h.open_and_hello();
    h.setup_device_ctx();
    json proof = h.signed_msg("ota_check", {{"current_version", "9.9.9"}}, "chk-0", 0);   // seq 0 <= last 0
    h.session->on_text(proof.dump());
    CHECK(h.failures.back().code == ErrorCode::ReplayDetected);
    CHECK(h.closes.back().first == 4004);
}

// Der erste signierte Frame nach hello_ack ist ein dp_report statt
// ota_check: die Session wird trotzdem RUNNING (on_ready), der Report wird
// normal zugestellt und es wird kein ota_none gesendet.
TEST_CASE("a verified first frame other than ota_check also opens the session and is dispatched")
{
    Harness h;
    h.open_and_hello();
    h.setup_device_ctx();
    h.session->on_text(h.signed_msg("dp_report", {{"dp", {{"System_RSSI", -50}}}}, "r-1").dump());
    CHECK(h.session->running());
    REQUIRE(h.ready.has_value());
    REQUIRE(h.reports.size() == 1);
    CHECK(h.reports[0]["System_RSSI"] == -50);
    // kein ota_none, weil kein ota_check kam
    for (const auto& f : h.sent) CHECK(f["type"] != "ota_none");
}

// Nach dem hello bleibt der Proof aus: 16 s spaeter (Default-Timeout 15 s)
// bricht tick() mit HandshakeFailed/"handshake_timeout" ab. Weitere
// tick()/on_text()-Aufrufe duerfen danach nichts mehr ausloesen.
TEST_CASE("handshake deadline also applies while waiting for the proof")
{
    Harness h;
    h.open_and_hello();
    h.now += 16s;
    h.session->tick(h.now);
    CHECK(h.failures.back().code == ErrorCode::HandshakeFailed);
    CHECK(h.closes.back().second == "handshake_timeout");

    // Danach: tick/on_text sind No-ops, abort feuert nicht noch einmal.
    const auto failures = h.failures.size();
    h.session->tick(h.now + 1s);
    h.session->on_text(h.hello().dump());
    CHECK(h.failures.size() == failures);
    CHECK(h.closes.size() == 1);
}

// Request im Zustand Closed (noch vor on_transport_open): er wird weder
// gesendet noch sofort beantwortet, sondern wartet im Dispatcher und
// scheitert erst beim Transportverlust mit dem dort uebergebenen
// Disconnected-Fehler.
TEST_CASE("requests before RUNNING wait unsent and fail when the transport is lost")
{
    Harness h;
    std::optional<Result<json>> outcome;
    h.session->request({.type = "dp_read", .body = {{"names", {"System_Uptime"}}}},
                       [&](Result<json> r) { outcome = std::move(r); });
    // Dispatcher ist bis RUNNING gesperrt: der Request wartet in der Queue ...
    CHECK_FALSE(outcome.has_value());
    CHECK(h.sent.empty());
    // ... und scheitert beim Transportverlust.
    h.session->on_transport_closed(disconnected_error("x"));
    REQUIRE(outcome.has_value());
    CHECK(outcome->error().code == ErrorCode::Disconnected);
}

// Ein Request, der vor dem hello abgesetzt wurde, bleibt zunaechst
// ungesendet und geht nach Erreichen von RUNNING spaetestens beim naechsten
// tick() als dp_read auf die Leitung.
TEST_CASE("queued requests are flushed once the session reaches RUNNING")
{
    Harness h;
    std::optional<Result<json>> outcome;
    h.session->on_transport_open();
    h.session->request({.type = "dp_read", .body = {{"names", {"System_Uptime"}}}},
                       [&](Result<json> r) { outcome = std::move(r); });
    CHECK(h.sent.empty());
    h.session->on_text(h.hello().dump());
    h.setup_device_ctx();
    h.session->on_text(h.signed_msg("ota_check", {}, "chk-1").dump());
    REQUIRE(h.session->running());
    h.session->tick(h.now);
    bool read_sent = false;
    for (const auto& f : h.sent) if (f["type"] == "dp_read") read_sent = true;
    CHECK(read_sent);
}

// dp_write mit 5000 Zeichen Nutzlast ueberschreitet die Empfangsgrenze der
// Firmware (kMaxControlFrameBytes = 4096): der Request scheitert sofort mit
// FrameTooLarge (Domain Protocol) und zaehlt in den Metriken als
// send_failure.
TEST_CASE("frames above the firmware limit are refused with FrameTooLarge")
{
    Harness h;
    h.run_to_running();
    std::optional<Result<json>> outcome;
    h.session->request({.type = "dp_write", .body = {{"dp", {{"Network_SSID", std::string(5000, 'x')}}}}},
                       [&](Result<json> r) { outcome = std::move(r); });
    REQUIRE(outcome.has_value());
    CHECK(outcome->error().code == ErrorCode::FrameTooLarge);
    CHECK(outcome->error().domain == ErrorDomain::Protocol);
    CHECK(h.session->metrics().send_failures == 1);
}

// Request mit einem Typ, den die Nachrichtentabelle nicht kennt: sofortige
// Completion mit UnexpectedMessage, ohne dass ein Frame gebaut wird.
TEST_CASE("unknown request types are refused before encoding")
{
    Harness h;
    h.run_to_running();
    std::optional<Result<json>> outcome;
    h.session->request({.type = "teleport"}, [&](Result<json> r) { outcome = std::move(r); });
    REQUIRE(outcome.has_value());
    CHECK(outcome->error().code == ErrorCode::UnexpectedMessage);
}

// Ein Body, der sich nicht kanonisieren laesst (NaN ist in JSON nicht
// darstellbar), kann nicht signiert werden: der Request scheitert mit
// MalformedMessage, nichts geht auf die Leitung und es fliegt keine
// Exception durch den Aufrufer.
TEST_CASE("a request whose body cannot be signed fails instead of throwing")
{
    Harness h;
    h.run_to_running();
    const auto sent_before = h.sent.size();
    std::optional<Result<json>> outcome;
    REQUIRE_NOTHROW(h.session->request(
        {.type = "dp_write", .body = {{"dp", {{"Fon_Min_Pressure", std::nan("")}}}}},
        [&](Result<json> r) { outcome = std::move(r); }));
    REQUIRE(outcome.has_value());
    REQUIRE_FALSE(outcome->has_value());
    CHECK(outcome->error().code == ErrorCode::MalformedMessage);
    CHECK(h.sent.size() == sent_before);
    CHECK(h.session->state() == SessionState::Running);
}

// Die Sendefunktion meldet im Betrieb false: der Request scheitert sofort
// mit TransportClosed, die Session selbst bleibt aber RUNNING.
TEST_CASE("a failing send function fails the request with TransportClosed")
{
    Harness h;
    h.run_to_running();
    h.send_ok = false;
    std::optional<Result<json>> outcome;
    h.session->request({.type = "dp_read", .body = {{"names", {"System_Uptime"}}}},
                       [&](Result<json> r) { outcome = std::move(r); });
    REQUIRE(outcome.has_value());
    CHECK(outcome->error().code == ErrorCode::TransportClosed);
    CHECK(h.session->running());   // die Session entscheidet nicht ueber den Transport
}

// Mit einer Policy, die ein Update anbietet: sie muss current_version und
// hw_rev aus dem ota_check sowie die Geraete-ID sehen. Die Antwort ist ein
// signiertes ota_available (seq 1, in_reply_to = msg_id des ota_check), das
// die Geraeteseite mit ihrem Kontext verifizieren kann.
TEST_CASE("OTA policy sees the proof data and the offer is signed")
{
    auto policy = std::make_shared<OfferPolicy>();
    auto config = Harness::default_config();
    config.ota_policy = policy;
    Harness h(std::move(config));
    h.open_and_hello();
    h.setup_device_ctx();
    h.session->on_text(h.signed_msg("ota_check", {{"current_version", "4.40.2"}, {"hw_rev", "2.1"}}, "chk-1").dump());
    REQUIRE(h.session->running());

    CHECK(policy->last_check.current_version == "4.40.2");
    CHECK(policy->last_check.hw_rev == "2.1");
    CHECK(policy->last_info.device_id == "esp32-test");

    const json& offer = h.sent.back();
    CHECK(offer["type"] == "ota_available");
    CHECK(offer["in_reply_to"] == "chk-1");
    CHECK(offer["version"] == "9.9.10");
    CHECK(offer["size"] == 123456);
    REQUIRE(offer.contains("auth"));
    CHECK(offer["auth"]["kid"] == "1");
    CHECK(offer["auth"]["seq"] == 1);
    // Das Geraet kann die Signatur mit demselben Kontext pruefen.
    CHECK(verify(offer, h.device_ctx, Direction::S2c).ok);
}

// Zaehlerlogik: das unsignierte dp_read verbraucht keine s2c-Sequenz, die
// signierten Typen (dp_write, command, ota_cancel) tragen kid "1" und
// zaehlen 1..3. msg_ids
// zaehlen jeden Request, send_message vergibt keine. Nach einer neuen
// Verbindung beginnen beide Zaehler wieder bei 1.
TEST_CASE("s2c sequence counts only signed messages, msg_ids count all requests, both restart per connection")
{
    Harness h;
    h.run_to_running();
    h.sent.clear();
    h.session->request({.type = "dp_read", .body = {{"names", {"System_Uptime"}}}}, [](auto) {});
    h.session->request({.type = "dp_write", .body = {{"dp", {{"Fon_Event_Label", 1}}}}}, [](auto) {});
    h.session->request({.type = "command", .body = {{"command", "restart"}}}, [](auto) {});
    h.session->send_message("ota_cancel", {{"reason", "test"}});
    REQUIRE(h.sent.size() == 4);
    CHECK_FALSE(h.sent[0].contains("auth"));   // dp_read ist kein Control
    CHECK(h.sent[1]["auth"]["kid"] == "1");
    CHECK(h.sent[1]["auth"]["seq"] == 1);
    CHECK(h.sent[2]["auth"]["seq"] == 2);
    CHECK(h.sent[3]["auth"]["seq"] == 3);
    CHECK(h.sent[0]["msg_id"] == "s-1");   // msg_ids zaehlen ALLE Requests ...
    CHECK(h.sent[1]["msg_id"] == "s-2");
    CHECK(h.sent[2]["msg_id"] == "s-3");
    CHECK_FALSE(h.sent[3].contains("msg_id"));   // send_message ohne Antworterwartung

    // Neue Verbindung: Zaehler und msg_ids starten neu.
    h.session->on_transport_closed(disconnected_error("x"));
    h.sent.clear();
    h.device_seq = 0;
    h.run_to_running();
    h.sent.clear();
    h.session->request({.type = "dp_write", .body = {{"dp", {{"Fon_Event_Label", 1}}}}}, [](auto) {});
    CHECK(h.sent[0]["auth"]["seq"] == 1);
    CHECK(h.sent[0]["msg_id"] == "s-1");
}

// Mit der stellbaren Uhr: last_tx() springt beim Senden von hello_ack und
// ota_none jeweils auf die aktuelle Zeit; established_at in ConnectionInfo
// ist der Zeitpunkt des akzeptierten Proofs.
TEST_CASE("last_tx advances with every sent frame and established_at is set on ready")
{
    Harness h;
    h.session->on_transport_open();
    const auto t0 = h.now;
    h.now += 2s;
    h.session->on_text(h.hello().dump());
    CHECK(h.session->last_tx() == t0 + 2s);   // hello_ack gesendet
    h.setup_device_ctx();
    h.now += 1s;
    h.session->on_text(h.signed_msg("ota_check", {}, "chk-1").dump());
    CHECK(h.session->last_tx() == t0 + 3s);   // ota_none
    CHECK(h.ready->established_at == t0 + 3s);
}

// Unaufgeforderte heartbeat-, device_alert-, ota_status-, error_report- und
// dp_report-Frames landen als typisierte Werte in den jeweiligen Callbacks;
// falsch typisierte oder fehlende Felder ergeben nullopt bzw. Leerwerte.
TEST_CASE("spontaneous events are parsed into their domain types")
{
    Harness h;
    h.run_to_running();
    // heartbeat: Felder und Empfangszeit (Session-Uhr) werden uebernommen.
    h.session->on_text(build_message("heartbeat", {{"uptime_s", 321}, {"fw_version", "9.9.9"}, {"fault_active", true}}).dump());
    REQUIRE(h.heartbeats.size() == 1);
    CHECK(h.heartbeats[0].uptime_s == 321);
    CHECK(h.heartbeats[0].fault_active);
    CHECK(h.heartbeats[0].received_at == h.now);

    // device_alert: value als String und fehlender threshold.
    h.session->on_text(build_message("device_alert", {{"code", "low"}, {"severity", "crit"}, {"datapoint", "Fon_Current_Pressure"},
                                                      {"value", "nicht-numerisch"}, {"detail", "d"}}).dump());
    REQUIRE(h.alerts.size() == 1);
    CHECK(h.alerts[0].code == "low");
    CHECK_FALSE(h.alerts[0].value.has_value());   // falscher Typ -> nullopt, kein Absturz
    CHECK_FALSE(h.alerts[0].threshold.has_value());

    // ota_status: Versuchszaehler und Fehlerdetail.
    h.session->on_text(build_message("ota_status", {{"target_version", "1.2.3"}, {"state", "failed"}, {"attempt", 2},
                                                    {"progress_pct", 55}, {"error", "sha"}, {"error_detail", "mismatch"}}).dump());
    REQUIRE(h.ota.size() == 1);
    CHECK(h.ota[0].attempt == 2);
    CHECK(h.ota[0].error_detail == "mismatch");

    // error_report: active_faults bleibt als JSON-Array erhalten.
    h.session->on_text(build_message("error_report", {{"status", "fault"}, {"active_faults", {4}}, {"log", json::array()}}).dump());
    REQUIRE(h.error_reports.size() == 1);
    CHECK(h.error_reports[0].active_faults == json({4}));

    // dp_report ohne dp-Feld liefert ein leeres Objekt, kein Absturz.
    h.session->on_text(build_message("dp_report", json::object()).dump());
    REQUIRE(h.reports.size() == 1);
    CHECK(h.reports[0].is_object());
    CHECK(h.reports[0].empty());
}

// Ein Antworttyp ohne in_reply_to sowie eine Antwort auf eine unbekannte
// msg_id ergeben je eine Warnung; ein Typ ausserhalb der Nachrichtentabelle
// geht ohne Warnung an on_unknown. Die Session bleibt RUNNING.
TEST_CASE("known types without a pending request are warnings, unknown types go to on_unknown")
{
    Harness h;
    h.run_to_running();
    // Bekannter Antworttyp ganz ohne in_reply_to.
    h.session->on_text(build_message("dp_write_result", {{"status", "applied"}}).dump());
    REQUIRE(h.warnings.size() == 1);
    CHECK(h.warnings[0].message_type == "dp_write_result");

    h.session->on_text(json{{"v", 2}, {"type", "dp_write_result"}, {"in_reply_to", "s-999"}, {"status", "applied"}}.dump());
    CHECK(h.warnings.size() == 2);   // Antwort auf unbekannte msg_id

    // Typ, den die Nachrichtentabelle nicht kennt (Vorwaertskompatibilitaet).
    h.session->on_text(R"({"v":2,"type":"history_batch","samples":[]})");
    REQUIRE(h.unknown.size() == 1);
    CHECK(h.unknown[0] == "history_batch");
    CHECK(h.warnings.size() == 2);
    CHECK(h.session->running());
}

// Signierte Frames im Betrieb: ein falscher kid und eine zurueckgesetzte
// Sequenz werden mit Warnung (kid_mismatch bzw. replay) verworfen, der
// korrekt signierte Frame dazwischen kommt an; die Session ueberlebt beides.
TEST_CASE("signed inbound with wrong kid or non-increasing seq is dropped, not fatal")
{
    Harness h;
    h.run_to_running();
    // Nachtraeglich geaenderter kid: Frame wird verworfen.
    json wrong_kid = h.signed_msg("dp_report", {{"dp", json::object()}}, "x-1");
    wrong_kid["auth"]["kid"] = "2";
    h.session->on_text(wrong_kid.dump());
    CHECK(h.reports.empty());
    CHECK(h.warnings.back().reason.find("kid_mismatch") != std::string::npos);

    // Gueltiger Frame kommt an; danach ein gueltig signierter Frame mit
    // bereits verbrauchter Sequenz 1 (die des Proofs).
    json good = h.signed_msg("dp_report", {{"dp", json::object()}}, "x-2");
    h.session->on_text(good.dump());
    CHECK(h.reports.size() == 1);
    json old = h.signed_msg("dp_report", {{"dp", json::object()}}, "x-3", 1);   // seq zurueck
    h.session->on_text(old.dump());
    CHECK(h.reports.size() == 1);
    CHECK(h.warnings.back().reason.find("replay") != std::string::npos);
    CHECK(h.session->running());
}

// metrics() zeigt nach einem gesendeten, noch unbeantworteten dp_read
// submitted=1, sent=1, in_flight=1 und queued=0.
TEST_CASE("metrics snapshot counts a sent, unanswered request")
{
    Harness h;
    h.run_to_running();
    h.session->request({.type = "dp_read", .body = {{"names", {"System_Uptime"}}}}, [](auto) {});
    const auto m = h.session->metrics();
    CHECK(m.submitted == 1);
    CHECK(m.sent == 1);
    CHECK(m.in_flight == 1);
    CHECK(m.queued == 0);
}

// Jeder Frame ist gueltiges JSON, als erster Handshake-Frame aber falsch
// typisiert (type oder device_id als Zahl, auth_schemes als String, ...)
// oder gar kein Objekt. Je Frame eine frische Session: on_text() darf nicht
// werfen und die Session darf nicht RUNNING werden.
TEST_CASE("malformed field types during the handshake abort cleanly instead of throwing")
{
    const std::vector<json> frames = {
        {{"type", 5}},
        {{"type", "hello"}, {"device_id", 7}},
        {{"type", "hello"}, {"device_id", "x"}, {"auth_schemes", "hmac-sha256"}},
        {{"type", "hello"}, {"device_id", "x"}, {"auth_schemes", {"hmac-sha256"}}, {"auth_kids", {1, 2}}},
        {{"type", "hello"}, {"device_id", "x"}, {"protocol_version", "two"}},
        {{"type", "hello"}, {"device_id", "x"}, {"client_nonce", json::array()}},
        json::array({1, 2, 3}),
    };
    for (const auto& frame : frames) {
        CAPTURE(frame.dump());
        Harness h;
        h.session->on_transport_open();
        REQUIRE_NOTHROW(h.session->on_text(frame.dump()));
        CHECK_FALSE(h.session->running());
    }
}

// Nach gueltigem hello kommt ein kaputter Proof (type als Zahl, auth als
// String, falsch typisierte auth-Felder, ota_check ohne Signatur): keine
// Exception aus on_text() und kein RUNNING.
TEST_CASE("malformed proof frames do not throw")
{
    const std::vector<json> frames = {
        {{"type", 5}},
        {{"type", "ota_check"}, {"auth", "nope"}},
        {{"type", "ota_check"}, {"auth", {{"kid", 1}, {"seq", "x"}, {"mac", 3}}}},
        {{"type", "ota_check"}, {"current_version", 4}},
    };
    for (const auto& frame : frames) {
        CAPTURE(frame.dump());
        Harness h;
        h.session->on_transport_open();
        h.session->on_text(Harness::hello().dump());
        REQUIRE_NOTHROW(h.session->on_text(frame.dump()));
        CHECK_FALSE(h.session->running());
    }
}

// Falsch typisierte Ereignis- und Antwortframes im Betrieb (je Frame eine
// frische Session im Zustand RUNNING): on_text() wirft nicht und die
// Session bleibt RUNNING.
TEST_CASE("malformed frames while RUNNING are dropped without throwing and the session survives")
{
    const std::vector<json> frames = {
        {{"type", 5}},
        {{"type", "dp_report"}, {"dp", 5}},
        {{"type", "dp_report"}, {"dp", {{"System_Uptime", 1}}}, {"seq", "x"}},
        {{"type", "dp_report"}, {"in_reply_to", 7}},
        {{"type", "heartbeat"}, {"uptime_s", "x"}, {"fw_version", 1}, {"fault_active", "yes"}},
        {{"type", "device_alert"}, {"code", 1}, {"value", "high"}, {"threshold", json::array()}},
        {{"type", "ota_status"}, {"attempt", "x"}, {"progress_pct", -1}, {"state", 3}},
        {{"type", "error_report"}, {"status", 1}},
        {{"type", "dp_write_result"}, {"in_reply_to", "s-99"}, {"auth", "bad"}},
        {{"type", "command_result"}, {"auth", {{"kid", 1}, {"seq", "x"}, {"mac", 3}}}},
    };
    for (const auto& frame : frames) {
        CAPTURE(frame.dump());
        Harness h;
        h.run_to_running();
        REQUIRE_NOTHROW(h.session->on_text(frame.dump()));
        CHECK(h.session->running());
    }
}

// DatapointManager, CommandService und LogService gegen einen Fake-Submit,
// der sofort die vorbereitete Antwort liefert: falsch typisierte Felder
// ergeben MalformedMessage als Fehlerwert statt einer Exception; bei
// dp_write_result und dp_report werden kaputte Nebenfelder toleriert.
TEST_CASE("services complete with MalformedMessage when a response has wrongly typed fields")
{
    // Antwort hat den richtigen Typ, aber kaputte Felder: die Completion muss
    // trotzdem genau einmal kommen (sonst haengt der synchrone Aufrufer).
    json reply;
    DatapointManager manager;
    CommandService commands;
    LogService logs;
    // submit beantwortet jeden Request synchron mit reply; runner fuehrt die
    // Arbeit direkt im aufrufenden Thread aus.
    auto submit = [&](protocol::RequestSpec, protocol::ResponseHandler handler) { handler(reply); };
    auto runner = [](std::function<void()> work) -> Status { work(); return ok(); };
    manager.bind(submit, runner);
    commands.bind(submit, runner);
    logs.bind(submit, runner, manager);

    // Kommando: status ist eine Zahl statt einer Zeichenkette.
    reply = {{"type", "command_result"}, {"status", 1}};
    auto command = commands.reboot();
    REQUIRE_FALSE(command.has_value());
    CHECK(command.error().code == ErrorCode::MalformedMessage);

    // Logs: falsch typisierte Felder im log_batch (Kopf bzw. Record) und ein
    // nicht boolesches ok im log_ack_result.
    reply = {{"type", "log_batch"}, {"boot_id", "x"}};
    auto batch = logs.read();
    REQUIRE_FALSE(batch.has_value());
    CHECK(batch.error().code == ErrorCode::MalformedMessage);

    reply = {{"type", "log_batch"}, {"records", {{{"s", "x"}}}}};
    CHECK(logs.read_previous().error().code == ErrorCode::MalformedMessage);

    reply = {{"type", "log_ack_result"}, {"ok", "yes"}};
    CHECK(logs.ack_previous(1).error().code == ErrorCode::MalformedMessage);

    // Schreiben: status als Zahl ist ein Fehler ...
    reply = {{"type", "dp_write_result"}, {"status", 5}};
    auto written = manager.write(dp::Fon_Event_Label, std::uint8_t{1});
    REQUIRE_FALSE(written.has_value());
    CHECK(written.error().code == ErrorCode::MalformedMessage);

    // ... falsch typisierte Zusatzfelder bei gueltigem status dagegen nicht.
    reply = {{"type", "dp_write_result"}, {"status", "applied"}, {"network_save", 1.5}, {"warning", 3}};
    CHECK(manager.write(dp::Fon_Event_Label, std::uint8_t{1}).has_value());

    // Lesen: dp ist kein Objekt -> erfolgreiches, aber leeres Ergebnis.
    reply = {{"type", "dp_report"}, {"dp", 5}, {"unknown", 7}};
    auto read = manager.read_names({"System_Uptime"});
    REQUIRE(read.has_value());
    CHECK(read->empty());
}

namespace {

// Provider, dessen resolve() eine Exception wirft (z. B. ein Backend, das
// seine Datenbank nicht erreicht).
struct ThrowingProvider final : CredentialProvider {
    Result<HmacKey> resolve(std::string_view, std::string_view) override
    {
        throw std::runtime_error("key store unavailable");
    }
};

}  // namespace

// Regression: on_text() sagt "wirft nie" zu, fing aber nur JSON-Exceptions.
// Eine Exception aus dem CredentialProvider lief bis auf den IO-Thread
// durch. Erwartet: kein Wurf, der Handshake scheitert mit einem Fehler und
// die Verbindung wird geschlossen.
TEST_CASE("an exception from the credential provider fails the handshake")
{
    ControllerSessionConfig config;
    config.credentials = std::make_shared<ThrowingProvider>();
    config.kid = "1";
    Harness h(std::move(config));

    h.session->on_transport_open();
    REQUIRE_NOTHROW(h.session->on_text(h.hello().dump()));
    CHECK_FALSE(h.session->running());
    REQUIRE(h.failures.size() == 1);
    CHECK(h.failures.back().code == ErrorCode::Internal);
    CHECK(h.closes.size() == 1);
}
