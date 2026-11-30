// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementation of the ControllerSession: handshake, proof, signing,
// dispatch.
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

constexpr const char* kLogCat = "PROTOCOL";

// 16 random bytes from the OpenSSL CSPRNG. Throws if the random generator
// fails — without a fresh nonce there is no session.
std::string random_nonce_b64()
{
    unsigned char raw[16];
    if (RAND_bytes(raw, sizeof raw) != 1) {
        throw std::runtime_error("RAND_bytes failed");
    }
    return base64_encode(raw, sizeof raw);
}

template <typename T>
std::optional<T> optional_number(const nlohmann::json& message, const char* key)
{
    const auto it = message.find(key);
    if (it == message.end() || !it->is_number()) return std::nullopt;
    return it->get<T>();
}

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

bool offers_auth_scheme(const nlohmann::json& hello)
{
    const auto schemes = hello.value("auth_schemes", nlohmann::json::array());
    return std::any_of(schemes.begin(), schemes.end(), [](const nlohmann::json& s) {
        return s.is_string() && s.get<std::string>() == kAuthScheme;
    });
}

// kid empty = no match; error is then the reason (error of the last
// resolution attempt) for on_failed.
struct KeyOffer {
    std::string kid;
    HmacKey key;
    Error error;
};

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

Heartbeat parse_heartbeat(const nlohmann::json& message, TimePoint received_at)
{
    Heartbeat heartbeat;
    heartbeat.uptime_s = message.value("uptime_s", std::uint32_t{0});
    heartbeat.firmware_version = message.value("fw_version", std::string{});
    heartbeat.fault_active = message.value("fault_active", false);
    heartbeat.received_at = received_at;
    return heartbeat;
}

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

ErrorReport parse_error_report(const nlohmann::json& message)
{
    ErrorReport report;
    report.status = message.value("status", std::string{});
    report.active_faults = message.value("active_faults", nlohmann::json::array());
    report.log = message.value("log", nlohmann::json::array());
    return report;
}

}  // namespace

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

// Sending stays blocked until RUNNING is reached.
ControllerSession::ControllerSession(ControllerSessionConfig config, SendFn send,
                                     CloseFn close, NowFn now)
    : config_(std::move(config)),
      send_(std::move(send)),
      close_(std::move(close)),
      now_(now ? std::move(now) : NowFn([] { return Clock::now(); })),
      dispatcher_([this](const RequestSpec& spec) { return encode_and_send(spec); },
                  config_.budget, config_.default_request_timeout)
{
    if (!config_.ota_policy) config_.ota_policy = no_update_policy();
    dispatcher_.set_sending_enabled(false);
    // Notices from the dispatcher (stragglers, wrong response type) take
    // the same path as the session's warnings.
    dispatcher_.set_warning_handler(
        [this](std::string reason, std::string type) {
            warn(std::move(reason), std::move(type));
        });
}

void ControllerSession::set_callbacks(Callbacks callbacks)
{
    callbacks_ = std::move(callbacks);
}

// Couples the dispatcher's send gate to the state: requests go onto the
// wire only in RUNNING, otherwise they stay in the queue.
void ControllerSession::enter(SessionState next)
{
    if (state_ == next) return;
    log::debug(kLogCat, std::string("session ") + std::string(to_string(state_)) +
                            " -> " + std::string(to_string(next)));
    state_ = next;
    dispatcher_.set_sending_enabled(next == SessionState::Running);
}

void ControllerSession::warn(std::string reason, std::string type,
                             std::optional<std::string> in_reply_to)
{
    log::debug(kLogCat, reason + " (type=" + type + ")");
    if (callbacks_.on_warning) {
        callbacks_.on_warning(ProtocolWarning{std::move(reason), std::move(type),
                                              std::move(in_reply_to)});
    }
}

// The device speaks first: nothing is sent here, only the state of the
// previous connection is discarded and the handshake deadline started.
void ControllerSession::on_transport_open()
{
    // Fresh nonce and counters per connection — anti-replay depends on it.
    auth_ = AuthContext{{}, {}, {}, random_nonce_b64(), ""};
    replay_ = AntiReplay{};
    s2c_seq_ = 0;
    msg_seq_ = 0;
    info_ = ConnectionInfo{};
    failed_ = false;
    last_tx_ = now_();
    handshake_deadline_ = now_() + config_.handshake_timeout;
    enter(SessionState::AwaitHello);
}

// on_failed is NOT called here — that is reserved for termination via
// abort().
void ControllerSession::on_transport_closed(const Error& error)
{
    enter(SessionState::Closed);
    dispatcher_.fail_all(error);
}

// failed_ ensures the abort happens only once per connection (it is
// reset in on_transport_open).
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

std::string ControllerSession::next_msg_id()
{
    return "s-" + std::to_string(++msg_seq_);
}

// Only on success is last_tx_ (the basis of the keepalive) advanced.
bool ControllerSession::transmit(const nlohmann::json& message)
{
    if (!send_) return false;
    if (!send_(message.dump())) return false;
    last_tx_ = now_();
    return true;
}

// Only types with AuthLevel Control are signed and consume an s2c
// counter. Must be the last step before sending (any later change
// breaks the MAC).
void ControllerSession::sign_if_control(nlohmann::json& message,
                                        const MessageMeta* meta)
{
    if (meta == nullptr || meta->auth != AuthLevel::Control) return;
    s2c_seq_++;
    sign(message, auth_, s2c_seq_, Direction::S2c);
}

// Sends past the dispatcher: no msg_id, no response correlation, no
// rate budget, no state check.
bool ControllerSession::send_message(std::string_view type,
                                     const nlohmann::json& body,
                                     const std::string& in_reply_to)
{
    nlohmann::json message = build_message(type, body, "", in_reply_to, now_ms());
    sign_if_control(message, find_meta(type));
    return transmit(message);
}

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

    const std::string msg_id = next_msg_id();
    nlohmann::json message = build_message(spec.type, spec.body, msg_id, "", now_ms());
    try {
        sign_if_control(message, meta);
    } catch (const std::exception& e) {
        // Body cannot be canonicalized (NaN/Inf, binary value): the request
        // fails instead of throwing the exception through the dispatcher.
        return fail(protocol_error(ErrorCode::MalformedMessage,
                                   spec.type + " cannot be signed: " + e.what()));
    }

    const std::string encoded = message.dump();
    if (encoded.size() > kMaxControlFrameBytes) {
        // The firmware closes the session on oversized frames; this is a
        // real application limit, not a transport detail.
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

// Allowed in every state: before RUNNING the request waits in the queue and
// fails at the latest with a timeout or when the connection closes.
void ControllerSession::request(RequestSpec spec, ResponseHandler handler)
{
    dispatcher_.submit(std::move(spec), std::move(handler), now_());
}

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

// In operation (Running) the frame is merely dropped and reported as a
// warning; during the handshake it is fatal (foreign client).
void ControllerSession::reject_frame(std::string warning, Error error,
                                     const std::string& close_reason)
{
    if (state_ == SessionState::Running) {
        warn(std::move(warning), "");
        return;
    }
    abort(std::move(error), 4000, close_reason);
}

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

    // Valid JSON with wrongly typed fields ({"type":5}, "seq":"x") makes
    // nlohmann::json::value()/get() throw. The exception must not reach the
    // IO thread: fatal during the handshake, just a drop in operation.
    try {
        switch (state_) {
        case SessionState::AwaitHello: handle_hello(message); break;
        case SessionState::AwaitProof: handle_proof(message); break;
        case SessionState::Running:    dispatch_running(message); break;
        case SessionState::Closed:     break;   // ignore after close
        }
    } catch (const nlohmann::json::exception& e) {
        reject_frame(std::string("malformed message discarded: ") + e.what(),
                     protocol_error(ErrorCode::MalformedMessage,
                                    std::string("malformed handshake message: ") +
                                        e.what()),
                     "invalid_json");
    } catch (const std::exception& e) {
        // Everything else comes from foreign code (CredentialProvider,
        // OtaPolicy, callbacks) and must not reach the IO thread either:
        // fatal during the handshake, just a drop in operation.
        reject_frame(std::string("message handling failed: ") + e.what(),
                     internal_error(std::string("handshake handler failed: ") +
                                    e.what()),
                     "internal_error");
    }
}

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

    read_device_identity(message, info_);
    log::info(kLogCat, "hello from " + info_.device_id + " (serial " + info_.serial +
                           ", fw " + info_.firmware_version + ", protocol v" +
                           std::to_string(info_.protocol_version) + ")");

    // The device's nonce goes into every MAC of this connection.
    auth_.client_nonce = message.value("client_nonce", std::string{});

    const bool scheme_ok = offers_auth_scheme(message);
    KeyOffer offer = resolve_offered_key(
        config_.credentials.get(), info_.device_id,
        message.value("auth_kids", nlohmann::json::array()));

    // Wrong device at the other end.
    if (!config_.expected_device_id.empty() &&
        info_.device_id != config_.expected_device_id) {
        reject_hello(message, "unknown_device",
                     make_error(ErrorDomain::Authentication, ErrorCode::AuthRejected,
                                "device identifies as '" + info_.device_id +
                                    "', expected '" + config_.expected_device_id +
                                    "'"));
        return;
    }

    // The error of the last resolution attempt goes to on_failed.
    if (!scheme_ok || offer.kid.empty()) {
        reject_hello(message, "auth_required", std::move(offer.error));
        return;
    }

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

// First signed frame after hello_ack (normally ota_check); only after
// that does the session count as RUNNING.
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

    info_.established_at = now_();
    log::info(kLogCat, "session established (device=" + info_.device_id +
                           ", kid=" + info_.auth_kid + ", fw=" +
                           info_.firmware_version + ")");

    // Normal case ota_check: respond first, then report RUNNING — this way
    // the OTA response goes onto the wire before any application requests.
    const bool is_ota_check = message.value("type", std::string{}) == kSessionProofMsg;
    if (is_ota_check) answer_ota_check(message);
    enter(SessionState::Running);
    if (callbacks_.on_ready) callbacks_.on_ready(info_);
    // Parity with the reference implementation: the first signed frame may
    // also be a different type — it has already been verified.
    if (!is_ota_check) dispatch_running(message, /*already_verified=*/true);
}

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

// false = drop the message (the warning is already reported); the session
// stays up (telemetry must not hinge on a single frame).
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

// true = the type is a known event, even if no callback is set and it was
// therefore silently dropped.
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

void ControllerSession::dispatch_running(const nlohmann::json& message,
                                         bool already_verified)
{
    const std::string type = message.value("type", std::string{});

    // The session proof was already verified in handle_proof() and has
    // consumed the replay counter — a second check would be a replay.
    if (!already_verified && message.contains("auth") &&
        !verify_inbound(message, type)) {
        return;
    }

    // Responses (in_reply_to set) belong to the dispatcher — including
    // late ones, which it only reports as a warning.
    if (dispatcher_.on_message(message)) return;

    if (deliver_event(type, message)) return;

    if (find_meta(type) == nullptr) {
        // Forward compatibility: do NOT treat unknown types as an error.
        if (callbacks_.on_unknown) callbacks_.on_unknown(type, message);
        return;
    }

    // Known type that only makes sense as a response (e.g. command_result
    // without in_reply_to): report, do not pass on.
    warn("unsolicited message without a pending request", type);
}

}  // namespace fountainer::protocol
