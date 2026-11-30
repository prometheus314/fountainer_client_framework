// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementierung der ControllerSession: Handshake, Proof, Signierung,
// Dispatch.
#include "fountainer/protocol/session.hpp"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <utility>

#include <openssl/rand.h>

#include "fountainer/logging/logger.hpp"
#include "fountainer/protocol/envelope.hpp"

namespace fountainer::protocol {

namespace {

// Log-Kategorie aller Ausgaben der Session.
constexpr const char* kLogCat = "PROTOCOL";

// Erzeugt die server_nonce: 16 Zufallsbytes aus dem OpenSSL-CSPRNG als
// Standard-Base64 (24 Zeichen inkl. "=="). Wirft std::runtime_error, wenn
// der Zufallsgenerator versagt — ohne frische Nonce gibt es keine Session.
std::string random_nonce_b64()
{
    unsigned char raw[16];
    if (RAND_bytes(raw, sizeof raw) != 1) {
        throw std::runtime_error("RAND_bytes failed");
    }
    return base64_encode(raw, sizeof raw);
}

// Optionales Zahlenfeld einer Nachricht lesen; fehlt es oder ist es keine
// Zahl, kommt nullopt zurueck (kein Fehler, kein Wurf).
template <typename T>
std::optional<T> optional_number(const nlohmann::json& message, const char* key)
{
    const auto it = message.find(key);
    if (it == message.end() || !it->is_number()) return std::nullopt;
    return it->get<T>();
}

// Uebernimmt die Geraeteidentitaet aus dem hello in info (fehlende Felder
// bleiben leer bzw. 0). Wirft bei falsch typisierten Feldern.
void read_device_identity(const nlohmann::json& hello, ConnectionInfo& info)
{
    info.device_id = hello.value("device_id", std::string{});
    info.serial = hello.value("serial", std::string{});
    info.firmware_version = hello.value("fw_version", std::string{});
    info.hardware_revision = hello.value("hw_rev", std::string{});
    info.boot_reason = hello.value("boot_reason", std::string{});
    info.protocol_version =
        static_cast<std::uint8_t>(hello.value("protocol_version", 0));
}

// true, wenn das hello unser Auth-Schema (hmac-sha256) in "auth_schemes"
// anbietet — ohne gemeinsames Schema wird der Handshake abgelehnt.
bool offers_auth_scheme(const nlohmann::json& hello)
{
    const auto schemes = hello.value("auth_schemes", nlohmann::json::array());
    return std::any_of(schemes.begin(), schemes.end(), [](const nlohmann::json& s) {
        return s.is_string() && s.get<std::string>() == kAuthScheme;
    });
}

// Ergebnis der Schluesselsuche im hello: kid leer = kein Treffer; error ist
// dann der Grund (Fehler des letzten Aufloeseversuchs) fuer on_failed.
struct KeyOffer {
    std::string kid;
    HmacKey key;
    Error error;
};

// Sucht den ersten vom Geraet angebotenen KID ("auth_kids"), den der
// CredentialProvider fuer device_id aufloesen kann. Ohne Provider bleibt
// kid leer und error nennt MissingCredentials.
KeyOffer resolve_offered_key(CredentialProvider* credentials,
                             const std::string& device_id,
                             const nlohmann::json& kids)
{
    KeyOffer offer;
    if (credentials == nullptr) {
        offer.error = config_error(ErrorCode::MissingCredentials,
                                   "no credential provider configured");
        return offer;
    }
    offer.error = make_error(ErrorDomain::Authentication, ErrorCode::UnknownKeyId,
                             "device offered no key id we can resolve");
    for (const auto& entry : kids) {
        if (!entry.is_string()) continue;
        const std::string candidate = entry.get<std::string>();
        auto resolved = credentials->resolve(device_id, candidate);
        if (resolved) {
            offer.kid = candidate;
            offer.key = std::move(*resolved);
            break;
        }
        offer.error = resolved.error();
    }
    return offer;
}

// Uebersetzt einen heartbeat in den Domaenentyp; received_at = Empfangszeit.
Heartbeat parse_heartbeat(const nlohmann::json& message, TimePoint received_at)
{
    Heartbeat heartbeat;
    heartbeat.uptime_s = message.value("uptime_s", std::uint32_t{0});
    heartbeat.firmware_version = message.value("fw_version", std::string{});
    heartbeat.fault_active = message.value("fault_active", false);
    heartbeat.received_at = received_at;
    return heartbeat;
}

// Uebersetzt einen device_alert in den Domaenentyp; value/threshold sind
// optional, received_at = Empfangszeit.
DeviceAlert parse_device_alert(const nlohmann::json& message, TimePoint received_at)
{
    DeviceAlert alert;
    alert.code = message.value("code", std::string{});
    alert.severity = message.value("severity", std::string{});
    alert.datapoint = message.value("datapoint", std::string{});
    alert.value = optional_number<float>(message, "value");
    alert.threshold = optional_number<float>(message, "threshold");
    alert.detail = message.value("detail", std::string{});
    alert.received_at = received_at;
    return alert;
}

// Uebersetzt einen ota_status (Fortschritt/Fehler eines OTA-Jobs) in den
// Domaenentyp.
OtaStatus parse_ota_status(const nlohmann::json& message)
{
    OtaStatus status;
    status.target_version = message.value("target_version", std::string{});
    status.state = message.value("state", std::string{});
    status.attempt = static_cast<std::uint8_t>(message.value("attempt", 0));
    status.progress_pct =
        static_cast<std::uint8_t>(message.value("progress_pct", 0));
    status.error = message.value("error", std::string{});
    status.error_detail = message.value("error_detail", std::string{});
    return status;
}

// Uebersetzt einen error_report (Status, aktive Fehler, Fehlerlog) in den
// Domaenentyp; fehlende Listen werden zu leeren Arrays.
ErrorReport parse_error_report(const nlohmann::json& message)
{
    ErrorReport report;
    report.status = message.value("status", std::string{});
    report.active_faults = message.value("active_faults", nlohmann::json::array());
    report.log = message.value("log", nlohmann::json::array());
    return report;
}

}  // namespace

// Zustandsname fuer Log- und Fehlermeldungen; "?" bei ungueltigem Wert.
std::string_view to_string(SessionState state) noexcept
{
    switch (state) {
    case SessionState::Closed:     return "closed";
    case SessionState::AwaitHello: return "await_hello";
    case SessionState::AwaitProof: return "await_proof";
    case SessionState::Running:    return "running";
    }
    return "?";
}

// Verdrahtet Session und Dispatcher: der Dispatcher sendet ueber
// encode_and_send() und meldet Warnungen ueber warn(). Ohne OTA-Policy gilt
// "kein Update". Senden bleibt gesperrt, bis RUNNING erreicht ist; die
// Session startet im Zustand Closed.
ControllerSession::ControllerSession(ControllerSessionConfig config, SendFn send,
                                     CloseFn close, NowFn now)
    : config_(std::move(config)),
      send_(std::move(send)),
      close_(std::move(close)),
      // Ohne injizierte Uhr gilt die monotone Systemuhr.
      now_(now ? std::move(now) : NowFn([] { return Clock::now(); })),
      // Sendefunktion des Dispatchers: Request kodieren und senden.
      dispatcher_([this](const RequestSpec& spec) { return encode_and_send(spec); },
                  config_.budget, config_.default_request_timeout)
{
    if (!config_.ota_policy) config_.ota_policy = no_update_policy();
    dispatcher_.set_sending_enabled(false);
    // Hinweise des Dispatchers (Nachzuegler, falscher Antworttyp) laufen
    // ueber denselben Weg wie die Warnungen der Session.
    dispatcher_.set_warning_handler(
        [this](std::string reason, std::string type) {
            warn(std::move(reason), std::move(type));
        });
}

// Ersetzt den kompletten Callback-Satz (nicht gesetzte Eintraege bleiben
// leer und werden beim Aufruf uebersprungen).
void ControllerSession::set_callbacks(Callbacks callbacks)
{
    callbacks_ = std::move(callbacks);
}

// Zustandswechsel mit Debug-Log. Koppelt die Sendefreigabe des Dispatchers
// an den Zustand: Requests gehen nur in RUNNING auf die Leitung, in allen
// anderen Zustaenden bleiben sie in der Queue.
void ControllerSession::enter(SessionState next)
{
    if (state_ == next) return;
    log::debug(kLogCat, std::string("session ") + std::string(to_string(state_)) +
                            " -> " + std::string(to_string(next)));
    state_ = next;
    dispatcher_.set_sending_enabled(next == SessionState::Running);
}

// Nicht-fatale Protokollauffaelligkeit: ins Debug-Log schreiben und, falls
// gesetzt, als ProtocolWarning an on_warning melden. Die Session laeuft
// weiter.
void ControllerSession::warn(std::string reason, std::string type,
                             std::optional<std::string> in_reply_to)
{
    log::debug(kLogCat, reason + " (type=" + type + ")");
    if (callbacks_.on_warning) {
        callbacks_.on_warning(ProtocolWarning{std::move(reason), std::move(type),
                                              std::move(in_reply_to)});
    }
}

// Transport steht (TLS/WebSocket): saemtlichen Sitzungszustand der
// vorherigen Verbindung verwerfen, Handshake-Frist starten und auf das
// hello des Geraets warten. Das Geraet spricht zuerst, wir senden nichts.
void ControllerSession::on_transport_open()
{
    // Frische Nonce und Zaehler pro Verbindung — Anti-Replay haengt daran.
    auth_ = AuthContext{{}, config_.kid, {}, random_nonce_b64(), ""};
    replay_ = AntiReplay{};
    s2c_seq_ = 0;
    msg_seq_ = 0;
    info_ = ConnectionInfo{};
    failed_ = false;
    last_tx_ = now_();
    handshake_deadline_ = now_() + config_.handshake_timeout;
    enter(SessionState::AwaitHello);
}

// Transport ist weg: Zustand Closed, alle wartenden und offenen Requests
// werden mit dem uebergebenen Fehler beendet. on_failed wird hier NICHT
// gerufen — das ist dem Abbruch durch abort() vorbehalten.
void ControllerSession::on_transport_closed(const Error& error)
{
    enter(SessionState::Closed);
    dispatcher_.fail_all(error);
}

// Fataler Abbruch der Session von unserer Seite (Handshake-/Auth-Fehler,
// Timeout): Requests scheitern lassen, Transport mit close_code/reason
// schliessen, on_failed melden. failed_ sorgt dafuer, dass das pro
// Verbindung nur einmal geschieht (wird in on_transport_open zurueckgesetzt).
void ControllerSession::abort(Error error, std::uint16_t close_code,
                              const std::string& reason)
{
    if (failed_) return;
    failed_ = true;
    log::warn(kLogCat, "closing session: " + reason + " (" + error.to_string() + ")");
    enter(SessionState::Closed);
    dispatcher_.fail_all(error);
    if (close_) close_(close_code, reason);
    if (callbacks_.on_failed) callbacks_.on_failed(std::move(error));
}

// Fortlaufende msg_id ("s-1", "s-2", ...) — eindeutig pro Verbindung, der
// Zaehler beginnt mit jedem on_transport_open() neu.
std::string ControllerSession::next_msg_id()
{
    return "s-" + std::to_string(++msg_seq_);
}

// Fertige Nachricht serialisieren und ueber die Sendefunktion abgeben.
// false, wenn keine Sendefunktion gesetzt ist oder sie ablehnt; nur bei
// Erfolg wird last_tx_ (Grundlage des Keepalive) fortgeschrieben.
bool ControllerSession::transmit(const nlohmann::json& message)
{
    if (!send_) return false;
    if (!send_(message.dump())) return false;
    last_tx_ = now_();
    return true;
}

// Signiert message mit dem naechsten s2c-Zaehler, wenn der Typ laut
// META-Tabelle AuthLevel Control hat; alle anderen Typen bleiben unsigniert
// und verbrauchen keinen Zaehler. Muss der letzte Schritt vor dem Senden
// sein (jede spaetere Aenderung bricht die MAC).
void ControllerSession::sign_if_control(nlohmann::json& message,
                                        const MessageMeta* meta)
{
    if (meta == nullptr || meta->auth != AuthLevel::Control) return;
    s2c_seq_++;
    sign(message, auth_, s2c_seq_, Direction::S2c);
}

// Sendet eine Nachricht am Dispatcher vorbei (keine msg_id, keine
// Antwortkorrelation, kein Rate-Budget, keine Zustandspruefung). Typen mit
// AuthLevel Control werden mit dem naechsten s2c-Zaehler signiert. Ein
// unbekannter Typ laesst build_message() werfen.
bool ControllerSession::send_message(std::string_view type,
                                     const nlohmann::json& body,
                                     const std::string& in_reply_to)
{
    nlohmann::json message = build_message(type, body, "", in_reply_to, now_ms());
    sign_if_control(message, find_meta(type));
    return transmit(message);
}

// Vom Dispatcher gerufen: Envelope bauen, Control-Typen signieren,
// Framegroesse pruefen und senden. Liefert die msg_id fuer die Korrelation.
Result<std::string> ControllerSession::encode_and_send(const RequestSpec& spec)
{
    if (state_ != SessionState::Running) {
        return fail(make_error(ErrorDomain::Disconnected, ErrorCode::NotConnected,
                               "session is " + std::string(to_string(state_)) +
                                   ", not running"));
    }
    const MessageMeta* meta = find_meta(spec.type);
    if (meta == nullptr) {
        return fail(protocol_error(ErrorCode::UnexpectedMessage,
                                   "unknown message type '" + spec.type + "'"));
    }

    // Envelope mit frischer msg_id; Control-Typen bekommen den naechsten
    // s2c-Zaehler und die MAC.
    const std::string msg_id = next_msg_id();
    nlohmann::json message = build_message(spec.type, spec.body, msg_id, "", now_ms());
    try {
        sign_if_control(message, meta);
    } catch (const std::exception& e) {
        // Body nicht kanonisierbar (NaN/Inf, Binaerwert): der Request
        // scheitert, statt die Exception durch den Dispatcher zu werfen.
        return fail(protocol_error(ErrorCode::MalformedMessage,
                                   spec.type + " cannot be signed: " + e.what()));
    }

    const std::string encoded = message.dump();
    if (encoded.size() > kMaxControlFrameBytes) {
        // Die Firmware schliesst bei zu grossen Frames die Session; das hier
        // ist eine echte Anwendungsgrenze, kein Transportdetail.
        return fail(make_error(ErrorDomain::Protocol, ErrorCode::FrameTooLarge,
                               spec.type + " frame is " +
                                   std::to_string(encoded.size()) +
                                   " bytes, device limit is " +
                                   std::to_string(kMaxControlFrameBytes)));
    }
    if (!send_ || !send_(encoded)) {
        return fail(make_error(ErrorDomain::Disconnected, ErrorCode::TransportClosed,
                               spec.type + " could not be sent"));
    }
    last_tx_ = now_();
    return msg_id;
}

// Request an den Dispatcher uebergeben. In jedem Zustand erlaubt: vor
// RUNNING wartet er in der Queue und scheitert spaetestens mit Timeout
// oder beim Schliessen der Verbindung.
void ControllerSession::request(RequestSpec spec, ResponseHandler handler)
{
    dispatcher_.submit(std::move(spec), std::move(handler), now_());
}

// Periodischer Zeitgeber: bricht einen Handshake ab, der die Frist
// ueberschritten hat (Close 4000, HandshakeFailed), und laesst sonst den
// Dispatcher Request-Deadlines pruefen und die Queue abarbeiten.
void ControllerSession::tick(TimePoint now)
{
    if ((state_ == SessionState::AwaitHello || state_ == SessionState::AwaitProof) &&
        now >= handshake_deadline_) {
        abort(make_error(ErrorDomain::Protocol, ErrorCode::HandshakeFailed,
                         "no Fountain handshake within the deadline"),
              4000, "handshake_timeout");
        return;
    }
    dispatcher_.tick(now);
}

// Nicht verarbeitbarer Frame: im Betrieb (Running) wird er nur verworfen
// und als Warnung gemeldet, im Handshake ist er fatal (Fremd-Client) und
// beendet die Session mit Close 4000 und close_reason.
void ControllerSession::reject_frame(std::string warning, Error error,
                                     const std::string& close_reason)
{
    if (state_ == SessionState::Running) {
        warn(std::move(warning), "");
        return;
    }
    abort(std::move(error), 4000, close_reason);
}

// Einstieg fuer jeden empfangenen Frame: JSON parsen, dann je nach Zustand
// an Handshake (hello/Proof) oder Betrieb weiterreichen.
void ControllerSession::on_text(std::string_view frame)
{
    nlohmann::json message =
        nlohmann::json::parse(frame, nullptr, /*allow_exceptions=*/false);
    if (!message.is_object()) {
        reject_frame("invalid JSON discarded",
                     protocol_error(ErrorCode::MalformedMessage,
                                    "peer sent something that is not a JSON object"),
                     "invalid_json");
        return;
    }

    // Gueltiges JSON mit falsch typisierten Feldern ({"type":5}, "seq":"x")
    // laesst nlohmann::json::value()/get() werfen. Die Exception darf den
    // IO-Thread nicht erreichen: im Handshake fatal, im Betrieb nur Drop.
    try {
        switch (state_) {
        case SessionState::AwaitHello: handle_hello(message); break;
        case SessionState::AwaitProof: handle_proof(message); break;
        case SessionState::Running:    dispatch_running(message); break;
        case SessionState::Closed:     break;   // nach Close ignorieren
        }
    } catch (const nlohmann::json::exception& e) {
        reject_frame(std::string("malformed message discarded: ") + e.what(),
                     protocol_error(ErrorCode::MalformedMessage,
                                    std::string("malformed handshake message: ") +
                                        e.what()),
                     "invalid_json");
    } catch (const std::exception& e) {
        // Alles andere stammt aus fremdem Code (CredentialProvider,
        // OtaPolicy, Callbacks) und darf den IO-Thread ebenfalls nicht
        // erreichen: im Handshake fatal, im Betrieb nur Drop.
        reject_frame(std::string("message handling failed: ") + e.what(),
                     internal_error(std::string("handshake handler failed: ") +
                                    e.what()),
                     "internal_error");
    }
}

// Lehnt das hello ab: hello_ack mit accepted=false und reason senden, dann
// die Session mit Close 4004 (gleicher reason) abbrechen; error geht an
// on_failed.
void ControllerSession::reject_hello(const nlohmann::json& hello,
                                     const std::string& reason, Error error)
{
    send_message("hello_ack",
                 {{"accepted", false},
                  {"reason", reason},
                  {"supported_protocols", {1, 2}},
                  {"server_ts", now_ms()}},
                 hello.value("msg_id", std::string{}));
    abort(std::move(error), 4004, reason);
}

// hello des Geraets: Identitaet und Auth-Angebot pruefen, Schluessel ueber
// den CredentialProvider aufloesen, hello_ack (accepted, server_nonce, kid)
// senden. Jeder Fehler beendet die Session mit 4000/4004.
void ControllerSession::handle_hello(const nlohmann::json& message)
{
    const std::string type = message.value("type", std::string{});
    if (type == "protocol_mismatch") {
        abort(protocol_error(ErrorCode::ProtocolMismatch,
                             "device reports no common protocol version"),
              4000, "protocol_mismatch");
        return;
    }
    if (type != "hello") {
        abort(protocol_error(ErrorCode::UnexpectedMessage,
                             "expected hello, got '" + type + "'"),
              4000, "expected_hello");
        return;
    }

    // Geraeteidentitaet aus dem hello uebernehmen (fehlende Felder = leer).
    read_device_identity(message, info_);
    log::info(kLogCat, "hello from " + info_.device_id + " (serial " + info_.serial +
                           ", fw " + info_.firmware_version + ", protocol v" +
                           std::to_string(info_.protocol_version) + ")");

    // Nonce des Geraets geht in jede MAC dieser Verbindung ein.
    auth_.client_nonce = message.value("client_nonce", std::string{});

    // Das Geraet muss unser Auth-Schema (hmac-sha256) anbieten ...
    const bool scheme_ok = offers_auth_scheme(message);
    // ... und einen KID, den wir aufloesen koennen.
    KeyOffer offer = resolve_offered_key(
        config_.credentials.get(), info_.device_id,
        message.value("auth_kids", nlohmann::json::array()));

    // Falsches Geraet am anderen Ende: ablehnendes hello_ack, Close 4004.
    if (!config_.expected_device_id.empty() &&
        info_.device_id != config_.expected_device_id) {
        reject_hello(message, "unknown_device",
                     make_error(ErrorDomain::Authentication, ErrorCode::AuthRejected,
                                "device identifies as '" + info_.device_id +
                                    "', expected '" + config_.expected_device_id +
                                    "'"));
        return;
    }

    // Kein gemeinsames Schema oder kein aufloesbarer Schluessel: ablehnen;
    // der Fehler des letzten Aufloeseversuchs geht an on_failed.
    if (!scheme_ok || offer.kid.empty()) {
        reject_hello(message, "auth_required", std::move(offer.error));
        return;
    }

    // Akzeptiert: Auth-Kontext der Verbindung festlegen, hello_ack mit
    // unserer server_nonce senden und auf den signierten Proof warten.
    auth_.key = offer.key.bytes();
    auth_.kid = offer.kid;
    auth_.device_id = info_.device_id;
    info_.auth_scheme = std::string(kAuthScheme);
    info_.auth_scope = std::string(kAuthScope);
    info_.auth_kid = offer.kid;

    send_message("hello_ack",
                 {{"accepted", true},
                  {"supported_protocols", {1, 2}},
                  {"server_ts", now_ms()},
                  {"auth_required", true},
                  {"auth_scheme", std::string(kAuthScheme)},
                  {"auth_scope", std::string(kAuthScope)},
                  {"auth_kid", offer.kid},
                  {"server_nonce", auth_.server_nonce}},
                 message.value("msg_id", std::string{}));
    enter(SessionState::AwaitProof);
}

// Erster signierter Frame nach hello_ack (normalerweise ota_check): Signatur
// und Replay-Zaehler pruefen; erst danach gilt die Session als RUNNING.
void ControllerSession::handle_proof(const nlohmann::json& message)
{
    const VerifyResult result = verify(message, auth_, Direction::C2s);
    if (!result.ok) {
        abort(make_error(ErrorDomain::Authentication, ErrorCode::AuthRejected,
                         "session proof failed: " + result.reason),
              4004, "auth_failed");
        return;
    }
    if (!replay_.check(message["auth"].value("seq", std::int64_t{0}))) {
        abort(make_error(ErrorDomain::Authentication, ErrorCode::ReplayDetected,
                         "session proof replayed"),
              4004, "auth_failed");
        return;
    }

    // Proof gueltig: das Geraet kennt den Schluessel und beide Nonces.
    info_.established_at = now_();
    log::info(kLogCat, "session established (device=" + info_.device_id +
                           ", kid=" + info_.auth_kid + ", fw=" +
                           info_.firmware_version + ")");

    // Regelfall ota_check: erst beantworten, dann RUNNING melden — so geht
    // die OTA-Antwort vor allen Requests der Anwendung auf die Leitung.
    const bool is_ota_check = message.value("type", std::string{}) == kSessionProofMsg;
    if (is_ota_check) answer_ota_check(message);
    enter(SessionState::Running);
    if (callbacks_.on_ready) callbacks_.on_ready(info_);
    // Paritaet zur Referenzimplementierung: der erste signierte Frame darf
    // auch ein anderer Typ sein — verifiziert wurde er bereits.
    if (!is_ota_check) dispatch_running(message, /*already_verified=*/true);
}

// Beantwortet den ota_check des Geraets nach der konfigurierten OtaPolicy:
// ota_available (Control, signiert) mit Version/URL/Hash/Groesse oder
// ota_none. Die Antwort traegt in_reply_to des ota_check.
void ControllerSession::answer_ota_check(const nlohmann::json& message)
{
    OtaCheck check;
    check.current_version = message.value("current_version", std::string{});
    check.hw_rev = message.value("hw_rev", std::string{});

    const OtaDecision decision = config_.ota_policy->check(info_, check);
    const std::string in_reply_to = message.value("msg_id", std::string{});

    if (const auto* available = std::get_if<OtaAvailable>(&decision)) {
        log::info(kLogCat, "offering OTA " + available->version);
        send_message("ota_available",
                     {{"version", available->version},
                      {"url", available->url},
                      {"sha256", available->sha256},
                      {"size", available->size}},
                     in_reply_to);
        return;
    }
    send_message("ota_none", nlohmann::json::object(), in_reply_to);
}

// Prueft einen signierten Frame im Betrieb: MAC und streng steigender
// Replay-Zaehler. false = Nachricht verwerfen (Warnung ist schon gemeldet);
// die Session bleibt bestehen (Telemetrie darf nicht an einem Frame haengen).
bool ControllerSession::verify_inbound(const nlohmann::json& message,
                                       const std::string& type)
{
    const VerifyResult result = verify(message, auth_, Direction::C2s);
    if (!result.ok) {
        warn("dropping message: " + result.reason, type);
        return false;
    }
    if (!replay_.check(message["auth"].value("seq", std::int64_t{0}))) {
        warn("dropping message: replay", type);
        return false;
    }
    return true;
}

// Uebersetzt ein spontanes Geraeteereignis in den Domaenentyp und ruft den
// passenden Callback. true = Typ ist ein bekanntes Ereignis (auch wenn kein
// Callback gesetzt ist und es deshalb stillschweigend verworfen wurde).
bool ControllerSession::deliver_event(const std::string& type,
                                      const nlohmann::json& message)
{
    if (type == "heartbeat") {
        if (callbacks_.on_heartbeat) {
            callbacks_.on_heartbeat(parse_heartbeat(message, now_()));
        }
        return true;
    }
    if (type == "dp_report") {
        if (callbacks_.on_dp_report) {
            const auto seq = optional_number<std::uint32_t>(message, "seq");
            callbacks_.on_dp_report(message.value("dp", nlohmann::json::object()),
                                    seq);
        }
        return true;
    }
    if (type == "device_alert") {
        if (callbacks_.on_device_alert) {
            callbacks_.on_device_alert(parse_device_alert(message, now_()));
        }
        return true;
    }
    if (type == "ota_status") {
        if (callbacks_.on_ota_status) {
            callbacks_.on_ota_status(parse_ota_status(message));
        }
        return true;
    }
    if (type == "error_report") {
        if (callbacks_.on_error_report) {
            callbacks_.on_error_report(parse_error_report(message));
        }
        return true;
    }
    return false;
}

// Betrieb: Signatur signierter Frames pruefen (Fehler = Drop + Warnung),
// Antworten an den Dispatcher, alles andere als Ereignis an die Callbacks.
void ControllerSession::dispatch_running(const nlohmann::json& message,
                                         bool already_verified)
{
    const std::string type = message.value("type", std::string{});

    // Der Session-Proof wurde schon in handle_proof() verifiziert und hat
    // den Replay-Zaehler verbraucht — ein zweiter Check waere ein Replay.
    if (!already_verified && message.contains("auth") &&
        !verify_inbound(message, type)) {
        return;
    }

    // Antworten (in_reply_to gesetzt) gehoeren dem Dispatcher — auch
    // verspaetete, die er nur noch als Warnung meldet.
    if (dispatcher_.on_message(message)) return;

    // Ab hier spontane Ereignisse des Geraets.
    if (deliver_event(type, message)) return;

    if (find_meta(type) == nullptr) {
        // Vorwaertskompatibilitaet: unbekannte Typen NICHT als Fehler werten.
        if (callbacks_.on_unknown) callbacks_.on_unknown(type, message);
        return;
    }

    // Bekannter Typ, der nur als Antwort Sinn ergibt (z. B. command_result
    // ohne in_reply_to): melden, nicht weiterreichen.
    warn("unsolicited message without a pending request", type);
}

}  // namespace fountainer::protocol
