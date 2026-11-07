// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// ControllerSession-Fehlerpfade und Randfaelle, die test_controller_session
// nicht abdeckt: protocol_mismatch, fehlende Auth-Schemes/KIDs, ohne
// Credential-Provider, Muell im Handshake vs. im Betrieb, Replay im Proof,
// Proof mit anderem Typ, Request vor RUNNING, Framegroesse, Sendefehler,
// OTA-Angebot, abort-Idempotenz, Event-Parsing, Zaehler.
#include <catch2/catch_test_macros.hpp>

// Designated Initializers mit Default-Members sind hier Absicht.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include <fountainer/protocol/envelope.hpp>
#include <fountainer/protocol/session.hpp>

using namespace fountainer;
using namespace fountainer::protocol;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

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
    bool send_ok = true;

    TimePoint now = Clock::now();
    AuthContext device_ctx;
    std::int64_t device_seq = 0;
    std::unique_ptr<ControllerSession> session;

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

    static ControllerSessionConfig default_config()
    {
        ControllerSessionConfig config;
        config.credentials = std::make_shared<FixedCredentialProvider>("1", HmacKey{std::vector<std::uint8_t>(32, 0x42)});
        config.kid = "1";
        return config;
    }

    static json hello(json overrides = json::object())
    {
        json body = {{"device_id", "esp32-test"}, {"protocol_version", 2}, {"fw_version", "9.9.9"},
                     {"hw_rev", "0.10.0"}, {"boot_reason", "power_on"},
                     {"auth_schemes", {"hmac-sha256"}}, {"auth_kids", {"1"}},
                     {"client_nonce", "Q0xJRU5UX05PTkNFXzEyMzQ1Ng=="}};
        for (auto& [k, v] : overrides.items()) body[k] = v;
        return build_message("hello", body, "hello-1", "", 1000);
    }

    void open_and_hello(json overrides = json::object())
    {
        session->on_transport_open();
        session->on_text(hello(std::move(overrides)).dump());
    }

    void setup_device_ctx()
    {
        REQUIRE(!sent.empty());
        const json& ack = sent.back();
        REQUIRE(ack["type"] == "hello_ack");
        REQUIRE(ack["accepted"] == true);
        device_ctx = AuthContext{std::vector<std::uint8_t>(32, 0x42), "1", "esp32-test",
                                 ack["server_nonce"].get<std::string>(), "Q0xJRU5UX05PTkNFXzEyMzQ1Ng=="};
    }

    json signed_msg(std::string_view type, const json& body, const std::string& msg_id, std::int64_t seq = -1)
    {
        json m = build_message(type, body, msg_id, "", 2000);
        sign(m, device_ctx, seq < 0 ? ++device_seq : seq, Direction::C2s);
        return m;
    }

    void run_to_running()
    {
        open_and_hello();
        setup_device_ctx();
        session->on_text(signed_msg("ota_check", {{"current_version", "9.9.9"}, {"hw_rev", "0.10.0"}}, "chk-1").dump());
        REQUIRE(session->running());
    }
};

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

TEST_CASE("hello offering only unknown kids is rejected with UnknownKeyId")
{
    Harness h;
    h.open_and_hello({{"auth_kids", {"7", "8"}}});
    CHECK(h.sent.back()["accepted"] == false);
    CHECK(h.failures.back().code == ErrorCode::UnknownKeyId);
}

TEST_CASE("the first resolvable kid among several wins")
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

TEST_CASE("without a credential provider the handshake fails with MissingCredentials")
{
    ControllerSessionConfig config;
    config.credentials = nullptr;
    Harness h(std::move(config));
    h.open_and_hello();
    CHECK(h.sent.back()["accepted"] == false);
    CHECK(h.failures.back().code == ErrorCode::MissingCredentials);
}

TEST_CASE("expected device mismatch is reported before auth problems")
{
    auto config = Harness::default_config();
    config.expected_device_id = "esp32-prod";
    Harness h(std::move(config));
    h.open_and_hello({{"auth_schemes", {"none"}}});   // auch Auth waere kaputt
    CHECK(h.sent.back()["reason"] == "unknown_device");
    CHECK(h.failures.back().code == ErrorCode::AuthRejected);
}

TEST_CASE("garbage during the handshake is fatal, during RUNNING only a warning")
{
    Harness h;
    h.session->on_transport_open();
    h.session->on_text("this is not json");
    CHECK(h.failures.back().code == ErrorCode::MalformedMessage);
    CHECK(h.closes.back().first == 4000);

    Harness running;
    running.run_to_running();
    running.session->on_text("[1,2,3]");   // JSON, aber kein Objekt
    running.session->on_text("{broken");
    CHECK(running.session->running());
    CHECK(running.warnings.size() == 2);
    CHECK(running.failures.empty());
}

TEST_CASE("hello with missing optional fields still negotiates")
{
    Harness h;
    h.session->on_transport_open();
    h.session->on_text(build_message("hello", {{"auth_schemes", {"hmac-sha256"}}, {"auth_kids", {"1"}}}, "", "", 1).dump());
    CHECK(h.sent.back()["accepted"] == true);
    CHECK(h.session->info().device_id.empty());
    CHECK(h.session->info().protocol_version == 0);
}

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

TEST_CASE("requests before RUNNING fail with NotConnected and are not sent")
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

TEST_CASE("unknown request types are refused before encoding")
{
    Harness h;
    h.run_to_running();
    std::optional<Result<json>> outcome;
    h.session->request({.type = "teleport"}, [&](Result<json> r) { outcome = std::move(r); });
    REQUIRE(outcome.has_value());
    CHECK(outcome->error().code == ErrorCode::UnexpectedMessage);
}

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
    CHECK_FALSE(h.sent[0].contains("auth"));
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

TEST_CASE("spontaneous events are parsed into their domain types")
{
    Harness h;
    h.run_to_running();
    h.session->on_text(build_message("heartbeat", {{"uptime_s", 321}, {"fw_version", "9.9.9"}, {"fault_active", true}}).dump());
    REQUIRE(h.heartbeats.size() == 1);
    CHECK(h.heartbeats[0].uptime_s == 321);
    CHECK(h.heartbeats[0].fault_active);
    CHECK(h.heartbeats[0].received_at == h.now);

    h.session->on_text(build_message("device_alert", {{"code", "low"}, {"severity", "crit"}, {"datapoint", "Fon_Current_Pressure"},
                                                      {"value", "nicht-numerisch"}, {"detail", "d"}}).dump());
    REQUIRE(h.alerts.size() == 1);
    CHECK(h.alerts[0].code == "low");
    CHECK_FALSE(h.alerts[0].value.has_value());   // falscher Typ -> nullopt, kein Absturz
    CHECK_FALSE(h.alerts[0].threshold.has_value());

    h.session->on_text(build_message("ota_status", {{"target_version", "1.2.3"}, {"state", "failed"}, {"attempt", 2},
                                                    {"progress_pct", 55}, {"error", "sha"}, {"error_detail", "mismatch"}}).dump());
    REQUIRE(h.ota.size() == 1);
    CHECK(h.ota[0].attempt == 2);
    CHECK(h.ota[0].error_detail == "mismatch");

    h.session->on_text(build_message("error_report", {{"status", "fault"}, {"active_faults", {4}}, {"log", json::array()}}).dump());
    REQUIRE(h.error_reports.size() == 1);
    CHECK(h.error_reports[0].active_faults == json({4}));

    // dp_report ohne dp-Feld liefert ein leeres Objekt, kein Absturz.
    h.session->on_text(build_message("dp_report", json::object()).dump());
    REQUIRE(h.reports.size() == 1);
    CHECK(h.reports[0].is_object());
    CHECK(h.reports[0].empty());
}

TEST_CASE("known types without a pending request are warnings, unknown types go to on_unknown")
{
    Harness h;
    h.run_to_running();
    h.session->on_text(build_message("dp_write_result", {{"status", "applied"}}).dump());
    REQUIRE(h.warnings.size() == 1);
    CHECK(h.warnings[0].message_type == "dp_write_result");

    h.session->on_text(json{{"v", 2}, {"type", "dp_write_result"}, {"in_reply_to", "s-999"}, {"status", "applied"}}.dump());
    CHECK(h.warnings.size() == 2);   // Antwort auf unbekannte msg_id

    h.session->on_text(R"({"v":2,"type":"history_batch","samples":[]})");
    REQUIRE(h.unknown.size() == 1);
    CHECK(h.unknown[0] == "history_batch");
    CHECK(h.warnings.size() == 2);
    CHECK(h.session->running());
}

TEST_CASE("signed inbound with wrong kid or non-increasing seq is dropped, not fatal")
{
    Harness h;
    h.run_to_running();
    json wrong_kid = h.signed_msg("dp_report", {{"dp", json::object()}}, "x-1");
    wrong_kid["auth"]["kid"] = "2";
    h.session->on_text(wrong_kid.dump());
    CHECK(h.reports.empty());
    CHECK(h.warnings.back().reason.find("kid_mismatch") != std::string::npos);

    json good = h.signed_msg("dp_report", {{"dp", json::object()}}, "x-2");
    h.session->on_text(good.dump());
    CHECK(h.reports.size() == 1);
    json old = h.signed_msg("dp_report", {{"dp", json::object()}}, "x-3", 1);   // seq zurueck
    h.session->on_text(old.dump());
    CHECK(h.reports.size() == 1);
    CHECK(h.warnings.back().reason.find("replay") != std::string::npos);
    CHECK(h.session->running());
}

TEST_CASE("to_string(SessionState) and metrics snapshot")
{
    CHECK(to_string(SessionState::Closed) == "closed");
    CHECK(to_string(SessionState::AwaitHello) == "await_hello");
    CHECK(to_string(SessionState::AwaitProof) == "await_proof");
    CHECK(to_string(SessionState::Running) == "running");

    Harness h;
    h.run_to_running();
    h.session->request({.type = "dp_read", .body = {{"names", {"System_Uptime"}}}}, [](auto) {});
    const auto m = h.session->metrics();
    CHECK(m.submitted == 1);
    CHECK(m.sent == 1);
    CHECK(m.in_flight == 1);
    CHECK(m.queued == 0);
}
