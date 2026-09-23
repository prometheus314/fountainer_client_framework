// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Spontane Geraeteereignisse als Domaenentypen (Konzept §18). Logging ist
// Observability — heartbeat/device_alert/ota_status/error_report gehoeren in
// die API, nicht nur in eine Logzeile.
//
// Zustellregel: Callbacks laufen NIE unter einem internen Mutex; der Client
// ruft sie auf seinem IO-Thread bzw. dem konfigurierten Callback-Executor.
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

struct Heartbeat {
    std::uint32_t uptime_s = 0;
    std::string firmware_version;
    bool fault_active = false;
    std::chrono::steady_clock::time_point received_at{};
};

struct DeviceAlert {
    std::string code;
    std::string severity;
    std::string datapoint;
    std::optional<float> value;
    std::optional<float> threshold;
    std::string detail;
    std::chrono::steady_clock::time_point received_at{};
};

struct OtaStatus {
    std::string target_version;
    std::string state;
    std::uint8_t attempt = 0;
    std::uint8_t progress_pct = 0;
    std::string error;
    std::string error_detail;
};

struct ErrorReport {
    std::string status;
    nlohmann::json active_faults;   // array
    nlohmann::json log;             // array
};

// Zustandswechsel des Clients inklusive Ursache beim Verbindungsverlust.
struct ConnectionStateChange {
    ClientState previous = ClientState::Disconnected;
    ClientState current = ClientState::Disconnected;
    std::optional<ConnectionInfo> info;   // gesetzt beim Wechsel nach Ready
    std::optional<Error> cause;           // gesetzt bei Verlust/Fehler
};

// Nicht-fataler Protokollhinweis: verworfene Nachricht, unbekannter Typ,
// unerwarteter Antworttyp. Fuer Diagnose, nicht fuer Kontrollfluss.
struct ProtocolWarning {
    std::string reason;
    std::string message_type;
    std::optional<std::string> in_reply_to;
};

// RAII-Abmeldung. Der Destruktor meldet ab; Kopieren ist nicht moeglich.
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

    void reset()
    {
        if (auto unsubscribe = std::exchange(unsubscribe_, nullptr)) unsubscribe();
    }

    [[nodiscard]] bool active() const noexcept { return unsubscribe_ != nullptr; }

private:
    Unsubscribe unsubscribe_;
};

// Typisierte Ereignisverteilung. Alle Handler laufen auf dem Callback-
// Executor des Clients.
class EventBus {
public:
    EventBus();
    ~EventBus();
    EventBus(const EventBus&) = delete;
    EventBus& operator=(const EventBus&) = delete;

    Subscription on_connection_state(std::function<void(const ConnectionStateChange&)>);
    Subscription on_heartbeat(std::function<void(const Heartbeat&)>);
    Subscription on_device_alert(std::function<void(const DeviceAlert&)>);
    Subscription on_ota_status(std::function<void(const OtaStatus&)>);
    Subscription on_error_report(std::function<void(const ErrorReport&)>);
    Subscription on_protocol_warning(std::function<void(const ProtocolWarning&)>);

    // Roh-Escape-Hatch fuer zukuenftige/unbekannte Nachrichtentypen — statt
    // die Verbindung zu trennen (Konzept §18).
    Subscription on_unknown_message(
        std::function<void(std::string_view, const nlohmann::json&)>);

    // --- von der Client-Implementierung benutzt ---
    void publish(const ConnectionStateChange& event);
    void publish(const Heartbeat& event);
    void publish(const DeviceAlert& event);
    void publish(const OtaStatus& event);
    void publish(const ErrorReport& event);
    void publish(const ProtocolWarning& event);
    void publish_unknown(std::string_view type, const nlohmann::json& message);

private:
    struct Impl;
    // shared + weak in den Subscription-Tokens: ein Token, das den Bus
    // ueberlebt, meldet sich beim Zerstoeren als No-op ab (kein Dangling).
    std::shared_ptr<Impl> impl_;
};

}  // namespace fountainer
