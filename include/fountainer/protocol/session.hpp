// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// ControllerSession — Fountain v2.2 in der CONTROLLER-Rolle ueber einem
// beliebigen Textransport.
//
// Rollenrichtung (Konzept §3.1): auf Netzwerkebene sind wir WebSocket-
// CLIENT, auf Protokollebene bleibt der ESP32 das DEVICE und beginnt mit
// hello. Wir spielen die Controller-/Server-Rolle: hello_ack, Proof
// verifizieren, OTA entscheiden, Control-Nachrichten signieren.
//
// Bewusst OHNE Asio: Senden/Schliessen/Uhrzeit werden injiziert, tick(now)
// treibt Deadlines. Damit ist die komplette Zustandsmaschine unit-testbar
// und im Backend ueber einer akzeptierten Verbindung wiederverwendbar.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include <fountainer/connection.hpp>
#include <fountainer/events.hpp>
#include <fountainer/protocol/auth.hpp>
#include <fountainer/protocol/dispatcher.hpp>
#include <fountainer/protocol/fountain_messages.hpp>
#include <fountainer/protocol/ota_policy.hpp>
#include <fountainer/security.hpp>

namespace fountainer::protocol {

enum class SessionState { Closed, AwaitHello, AwaitProof, Running };

std::string_view to_string(SessionState state) noexcept;

struct ControllerSessionConfig {
    std::shared_ptr<CredentialProvider> credentials;
    std::string kid = "1";                 // den wir dem Geraet anbieten
    std::string expected_device_id;        // "" = jede Identitaet zulassen
    std::shared_ptr<OtaPolicy> ota_policy; // nullptr = NoUpdatePolicy
    std::chrono::milliseconds handshake_timeout{15000};
    std::chrono::milliseconds default_request_timeout{10000};
    RateBudget budget{};
};

class ControllerSession {
public:
    using SendFn = std::function<bool(std::string)>;
    using CloseFn = std::function<void(std::uint16_t, std::string)>;
    using NowFn = std::function<TimePoint()>;

    struct Callbacks {
        // Fountain RUNNING erreicht — erst DAS ist "verbunden".
        std::function<void(const ConnectionInfo&)> on_ready;
        // Handshake/Authentisierung endgueltig gescheitert.
        std::function<void(Error)> on_failed;
        // NUR unaufgeforderte Reports; Antworten auf dp_read laufen ueber
        // den Dispatcher zum Aufrufer.
        std::function<void(const nlohmann::json& dp, std::optional<std::uint32_t> seq)>
            on_dp_report;
        std::function<void(const Heartbeat&)> on_heartbeat;
        std::function<void(const DeviceAlert&)> on_device_alert;
        std::function<void(const OtaStatus&)> on_ota_status;
        std::function<void(const ErrorReport&)> on_error_report;
        std::function<void(const ProtocolWarning&)> on_warning;
        std::function<void(std::string_view, const nlohmann::json&)> on_unknown;
    };

    ControllerSession(ControllerSessionConfig config, SendFn send, CloseFn close,
                      NowFn now = nullptr);

    void set_callbacks(Callbacks callbacks);

    // --- Transportereignisse ---
    void on_transport_open();
    void on_transport_closed(const Error& error);
    void on_text(std::string_view frame);

    // Deadlines (Handshake + Requests) pruefen und wartende Requests senden.
    void tick(TimePoint now);

    // --- Anwendung ---
    // Der Handler wird garantiert genau einmal gerufen.
    void request(RequestSpec spec, ResponseHandler handler);

    // Nachricht ohne Antworterwartung (hello_ack, ota_none, ...).
    bool send_message(std::string_view type, const nlohmann::json& body,
                      const std::string& in_reply_to = "");

    [[nodiscard]] SessionState state() const noexcept { return state_; }
    [[nodiscard]] bool running() const noexcept
    {
        return state_ == SessionState::Running;
    }
    [[nodiscard]] const ConnectionInfo& info() const noexcept { return info_; }
    [[nodiscard]] DispatcherMetrics metrics() const { return dispatcher_.metrics(); }

    // Zeitpunkt des zuletzt GESENDETEN Frames — Grundlage fuer den
    // Fountain-Keepalive (das Geraet zaehlt nur empfangene Frames gegen
    // sein 300-s-Idle-Timeout, ein WS-Ping hilft nicht).
    [[nodiscard]] TimePoint last_tx() const noexcept { return last_tx_; }

private:
    void handle_hello(const nlohmann::json& message);
    void handle_proof(const nlohmann::json& message);
    // already_verified: Signatur und Replay-Zaehler wurden bereits in
    // handle_proof() geprueft (erster signierter Frame nach dem Handshake).
    void dispatch_running(const nlohmann::json& message, bool already_verified = false);
    void answer_ota_check(const nlohmann::json& message);

    Result<std::string> encode_and_send(const RequestSpec& spec);
    bool transmit(const nlohmann::json& message);
    void enter(SessionState next);
    void abort(Error error, std::uint16_t close_code, const std::string& reason);
    void warn(std::string reason, std::string type,
              std::optional<std::string> in_reply_to = std::nullopt);
    std::string next_msg_id();

    ControllerSessionConfig config_;
    SendFn send_;
    CloseFn close_;
    NowFn now_;
    Callbacks callbacks_;

    RequestDispatcher dispatcher_;

    SessionState state_ = SessionState::Closed;
    AuthContext auth_{};
    AntiReplay replay_{};
    std::int64_t s2c_seq_ = 0;
    std::int64_t msg_seq_ = 0;
    ConnectionInfo info_{};

    TimePoint handshake_deadline_{};
    TimePoint last_tx_{};
    bool failed_ = false;
};

}  // namespace fountainer::protocol
