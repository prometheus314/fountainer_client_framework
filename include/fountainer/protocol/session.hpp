// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// ControllerSession — Fountain v2.2 in the CONTROLLER role over an arbitrary
// text transport. Role direction (concept §3.1): at the network level we are
// the WebSocket CLIENT, at the protocol level the ESP32 starts as DEVICE
// with hello; we reply with hello_ack, verify the proof, decide on OTA and
// sign control messages. No Asio: send/close/clock are injected, tick(now)
// drives deadlines (unit-testable).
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

// AwaitHello waits for the device's hello, AwaitProof for the first signed
// frame. The dispatcher sends requests only in Running.
enum class SessionState { Closed, AwaitHello, AwaitProof, Running };

std::string_view to_string(SessionState state) noexcept;

struct ControllerSessionConfig {
    std::shared_ptr<CredentialProvider> credentials;
    std::string expected_device_id;        // "" = accept any identity
    std::shared_ptr<OtaPolicy> ota_policy; // nullptr = NoUpdatePolicy
    std::chrono::milliseconds handshake_timeout{15000};
    std::chrono::milliseconds default_request_timeout{10000};
    RateBudget budget{};
};

// Not thread-safe; binds this internally and must not be copied or moved
// after construction. Reusable across several connections
// (on_transport_open() resets the state).
class ControllerSession {
public:
    // false = could not be sent.
    using SendFn = std::function<bool(std::string)>;
    // WebSocket close code and reason.
    using CloseFn = std::function<void(std::uint16_t, std::string)>;
    using NowFn = std::function<TimePoint()>;

    // Empty entries are skipped. Called synchronously from on_text()/tick().
    struct Callbacks {
        // Fountain RUNNING reached — only THAT is "connected".
        std::function<void(const ConnectionInfo&)> on_ready;
        std::function<void(Error)> on_failed;
        // ONLY unsolicited reports; responses to dp_read go through the
        // dispatcher to the caller.
        std::function<void(const nlohmann::json& dp, std::optional<std::uint32_t> seq)>
            on_dp_report;
        std::function<void(const Heartbeat&)> on_heartbeat;
        std::function<void(const DeviceAlert&)> on_device_alert;
        std::function<void(const OtaStatus&)> on_ota_status;
        std::function<void(const ErrorReport&)> on_error_report;
        std::function<void(const ProtocolWarning&)> on_warning;
        // Message type outside the META table (type, raw message).
        std::function<void(std::string_view, const nlohmann::json&)> on_unknown;
    };

    // now = nullptr means steady_clock::now().
    ControllerSession(ControllerSessionConfig config, SendFn send, CloseFn close,
                      NowFn now = nullptr);

    // Set before on_transport_open().
    void set_callbacks(Callbacks callbacks);

    // New connection: fresh nonce/counters, handshake deadline starts.
    void on_transport_open();
    void on_transport_closed(const Error& error);
    // Never throws: junk in the handshake ends the session (close 4000/4004);
    // in operation it is discarded (on_warning).
    void on_text(std::string_view frame);

    void tick(TimePoint now);

    // The handler is called exactly once. Outside Running the request waits in
    // the queue (timeout keeps running).
    void request(RequestSpec spec, ResponseHandler handler);

    // No response expected (hello_ack, ota_none, ...): sends immediately,
    // bypassing the dispatcher and without checking state or frame size; control
    // types are signed. Throws std::runtime_error on an unknown type.
    bool send_message(std::string_view type, const nlohmann::json& body,
                      const std::string& in_reply_to = "");

    [[nodiscard]] SessionState state() const noexcept { return state_; }
    [[nodiscard]] bool running() const noexcept
    {
        return state_ == SessionState::Running;
    }
    // Complete only in Running; cleared on every on_transport_open().
    [[nodiscard]] const ConnectionInfo& info() const noexcept { return info_; }
    // Across all connections of the instance.
    [[nodiscard]] DispatcherMetrics metrics() const { return dispatcher_.metrics(); }

    // Last frame SENT — basis of the Fountain keepalive (the device counts
    // only received frames against its idle timeout, no WS ping).
    [[nodiscard]] TimePoint last_tx() const noexcept { return last_tx_; }

private:
    void handle_hello(const nlohmann::json& message);
    void handle_proof(const nlohmann::json& message);
    // already_verified: signature and replay were checked in handle_proof().
    void dispatch_running(const nlohmann::json& message, bool already_verified = false);
    void answer_ota_check(const nlohmann::json& message);
    // hello_ack(accepted=false, reason), close 4004, error to on_failed.
    void reject_hello(const nlohmann::json& hello, const std::string& reason,
                      Error error);
    // In Running a warning only, else abort with close 4000 and close_reason.
    void reject_frame(std::string warning, Error error,
                      const std::string& close_reason);
    bool verify_inbound(const nlohmann::json& message, const std::string& type);
    // false = type is not an event type.
    bool deliver_event(const std::string& type, const nlohmann::json& message);
    void sign_if_control(nlohmann::json& message, const MessageMeta* meta);

    // Envelope, signature, size check (FrameTooLarge); returns the msg_id.
    Result<std::string> encode_and_send(const RequestSpec& spec);
    bool transmit(const nlohmann::json& message);
    void enter(SessionState next);
    // Once per connection: open requests fail, close, on_failed.
    void abort(Error error, std::uint16_t close_code, const std::string& reason);
    void warn(std::string reason, std::string type,
              std::optional<std::string> in_reply_to = std::nullopt);
    // Consecutive msg_id "s-<n>", restarting at 1 per connection.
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
