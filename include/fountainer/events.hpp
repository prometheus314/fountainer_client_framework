// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Unsolicited device events as domain types (concept §18). Callbacks NEVER
// run under an internal mutex; the client invokes them on its IO thread.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <fountainer/connection.hpp>
#include <fountainer/error.hpp>

namespace fountainer {

// received_at = local time of receipt.
struct Heartbeat {
    std::uint32_t uptime_s = 0;
    std::string firmware_version;
    bool fault_active = false;
    std::chrono::steady_clock::time_point received_at{};
};

// value/threshold are only set if the message carries numbers there.
struct DeviceAlert {
    std::string code;
    std::string severity;
    std::string datapoint;
    std::optional<float> value;
    std::optional<float> threshold;
    std::string detail;
    std::chrono::steady_clock::time_point received_at{};
};

// state, error and error_detail are unchecked wire strings from the firmware.
struct OtaStatus {
    std::string target_version;
    std::string state;
    std::uint8_t attempt = 0;
    std::uint8_t progress_pct = 0;
    std::string error;
    std::string error_detail;
};

// active_faults and log are raw JSON (an empty array if absent).
struct ErrorReport {
    std::string status;
    nlohmann::json active_faults;   // array
    nlohmann::json log;             // array
};

struct ConnectionStateChange {
    ClientState previous = ClientState::Disconnected;
    ClientState current = ClientState::Disconnected;
    std::optional<ConnectionInfo> info;   // set on the transition to Ready
    std::optional<Error> cause;           // set on loss/error
};

// Non-fatal notice; for diagnostics, not for control flow.
struct ProtocolWarning {
    std::string reason;
    std::string message_type;
    std::optional<std::string> in_reply_to;
};

// RAII: the destructor unsubscribes.
class Subscription {
public:
    using Unsubscribe = std::function<void()>;

    Subscription() = default;
    explicit Subscription(Unsubscribe unsubscribe)
        : unsubscribe_(std::move(unsubscribe))
    {
    }
    ~Subscription() { reset(); }

    Subscription(const Subscription&) = delete;
    Subscription& operator=(const Subscription&) = delete;

    Subscription(Subscription&& other) noexcept
        : unsubscribe_(std::exchange(other.unsubscribe_, nullptr))
    {
    }
    Subscription& operator=(Subscription&& other) noexcept
    {
        if (this != &other) {
            reset();
            unsubscribe_ = std::exchange(other.unsubscribe_, nullptr);
        }
        return *this;
    }

    // Unsubscribes immediately; further calls are no-ops. A delivery already
    // in progress may still reach the handler once more.
    void reset()
    {
        if (auto unsubscribe = std::exchange(unsubscribe_, nullptr)) unsubscribe();
    }

    [[nodiscard]] bool active() const noexcept { return unsubscribe_ != nullptr; }

private:
    Unsubscribe unsubscribe_;
};

// Handlers run on the thread that calls publish() (client: IO thread).
class EventBus {
public:
    EventBus();
    ~EventBus();
    EventBus(const EventBus&) = delete;
    EventBus& operator=(const EventBus&) = delete;

    // Delivery in registration order; unsubscribing inside a callback is
    // allowed. An empty handler yields an inactive token.

    Subscription on_connection_state(std::function<void(const ConnectionStateChange&)>);
    Subscription on_heartbeat(std::function<void(const Heartbeat&)>);
    Subscription on_device_alert(std::function<void(const DeviceAlert&)>);
    Subscription on_ota_status(std::function<void(const OtaStatus&)>);
    Subscription on_error_report(std::function<void(const ErrorReport&)>);
    Subscription on_protocol_warning(std::function<void(const ProtocolWarning&)>);

    // Raw escape hatch for future/unknown message types — instead of dropping
    // the connection (concept §18).
    Subscription on_unknown_message(
        std::function<void(std::string_view, const nlohmann::json&)>);

    // Used by the client implementation: synchronously invokes the registered
    // handlers on the calling thread (copy of the handler list, no lock).

    void publish(const ConnectionStateChange& event);
    void publish(const Heartbeat& event);
    void publish(const DeviceAlert& event);
    void publish(const OtaStatus& event);
    void publish(const ErrorReport& event);
    void publish(const ProtocolWarning& event);
    void publish_unknown(std::string_view type, const nlohmann::json& message);

private:
    struct Impl;
    // shared + weak in the tokens: they may outlive the bus.
    std::shared_ptr<Impl> impl_;
};

}  // namespace fountainer
