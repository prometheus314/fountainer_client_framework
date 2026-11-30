// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Spontane Geraeteereignisse als Domaenentypen (Konzept §18). Logging ist
// Observability — heartbeat/device_alert/ota_status/error_report gehoeren in
// die API, nicht nur in eine Logzeile.
//
// Zustellregel: Callbacks laufen NIE unter einem internen Mutex; der Client
// ruft sie auf seinem IO-Thread.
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

// Periodisches Lebenszeichen des Geraets (heartbeat). received_at ist der
// lokale Empfangszeitpunkt; fehlende Felder bleiben 0/leer/false.
struct Heartbeat {
    std::uint32_t uptime_s = 0;
    std::string firmware_version;
    bool fault_active = false;
    std::chrono::steady_clock::time_point received_at{};
};

// Alarmmeldung des Geraets (device_alert), Strings unveraendert vom Draht.
// value/threshold sind nur gesetzt, wenn die Nachricht dort Zahlen traegt.
struct DeviceAlert {
    std::string code;
    std::string severity;
    std::string datapoint;
    std::optional<float> value;
    std::optional<float> threshold;
    std::string detail;
    std::chrono::steady_clock::time_point received_at{};
};

// Fortschritts-/Ergebnismeldung eines OTA-Jobs (ota_status). state, error
// und error_detail sind die Wire-Strings der Firmware, ungeprueft uebernommen.
struct OtaStatus {
    std::string target_version;
    std::string state;
    std::uint8_t attempt = 0;
    std::uint8_t progress_pct = 0;
    std::string error;
    std::string error_detail;
};

// Fehlerbericht des Geraets (error_report). active_faults und log werden
// als rohes JSON durchgereicht (fehlen sie, leeres Array).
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
    // Abmeldeaktion; wird hoechstens einmal ausgefuehrt.
    using Unsubscribe = std::function<void()>;

    // Leeres Token ohne Abmeldung (active() == false).
    Subscription() = default;
    // Von EventBus/DatapointManager erzeugt; unsubscribe entfernt den Handler.
    explicit Subscription(Unsubscribe unsubscribe)
        : unsubscribe_(std::move(unsubscribe))
    {
    }
    // Meldet ein noch aktives Abo ab.
    ~Subscription() { reset(); }

    Subscription(const Subscription&) = delete;
    Subscription& operator=(const Subscription&) = delete;

    // Verschieben uebertraegt die Abmeldung; die Quelle wird inaktiv.
    Subscription(Subscription&& other) noexcept
        : unsubscribe_(std::exchange(other.unsubscribe_, nullptr))
    {
    }
    // Wie oben; ein bereits gehaltenes Abo wird vorher abgemeldet.
    Subscription& operator=(Subscription&& other) noexcept
    {
        if (this != &other) {
            reset();
            unsubscribe_ = std::exchange(other.unsubscribe_, nullptr);
        }
        return *this;
    }

    // Meldet sofort ab; weitere Aufrufe sind No-ops. Eine gerade laufende
    // Zustellung kann den Handler noch einmal erreichen.
    void reset()
    {
        if (auto unsubscribe = std::exchange(unsubscribe_, nullptr)) unsubscribe();
    }

    // true, solange das Token noch eine Abmeldung haelt.
    [[nodiscard]] bool active() const noexcept { return unsubscribe_ != nullptr; }

private:
    Unsubscribe unsubscribe_;
};

// Typisierte Ereignisverteilung. Alle Handler laufen auf dem Thread, der
// publish() ruft (im Client der IO-Thread).
class EventBus {
public:
    // Legt die (leeren) Handlerlisten an.
    EventBus();
    // Tokens, die den Bus ueberleben, melden danach als No-op ab.
    ~EventBus();
    EventBus(const EventBus&) = delete;
    EventBus& operator=(const EventBus&) = delete;

    // on_*: Handler registrieren; das Token meldet beim Zerstoeren ab.
    // Zustellung in Registrierungsreihenfolge, Abmelden im Callback erlaubt.
    // Ein leerer Handler ergibt ein inaktives Token.

    // Zustandswechsel des Clients (inkl. Ursache bei Verlust).
    Subscription on_connection_state(std::function<void(const ConnectionStateChange&)>);
    // Heartbeats des Geraets.
    Subscription on_heartbeat(std::function<void(const Heartbeat&)>);
    // Alarmmeldungen des Geraets.
    Subscription on_device_alert(std::function<void(const DeviceAlert&)>);
    // OTA-Statusmeldungen.
    Subscription on_ota_status(std::function<void(const OtaStatus&)>);
    // Fehlerberichte des Geraets.
    Subscription on_error_report(std::function<void(const ErrorReport&)>);
    // Nicht-fatale Hinweise der Protokollschicht.
    Subscription on_protocol_warning(std::function<void(const ProtocolWarning&)>);

    // Roh-Escape-Hatch fuer zukuenftige/unbekannte Nachrichtentypen — statt
    // die Verbindung zu trennen (Konzept §18).
    Subscription on_unknown_message(
        std::function<void(std::string_view, const nlohmann::json&)>);

    // --- von der Client-Implementierung benutzt ---
    // Ruft synchron alle zu diesem Zeitpunkt registrierten Handler des
    // Ereignistyps auf dem aufrufenden Thread (ueber eine Kopie der
    // Handlerliste, ohne gehaltenes Lock).

    // Zustandswechsel des Clients zustellen.
    void publish(const ConnectionStateChange& event);
    // Heartbeat zustellen.
    void publish(const Heartbeat& event);
    // Alarmmeldung zustellen.
    void publish(const DeviceAlert& event);
    // OTA-Status zustellen.
    void publish(const OtaStatus& event);
    // Fehlerbericht zustellen.
    void publish(const ErrorReport& event);
    // Protokollwarnung zustellen.
    void publish(const ProtocolWarning& event);
    // Nachricht unbekannten Typs samt Typnamen zustellen.
    void publish_unknown(std::string_view type, const nlohmann::json& message);

private:
    struct Impl;
    // shared + weak in den Subscription-Tokens: ein Token, das den Bus
    // ueberlebt, meldet sich beim Zerstoeren als No-op ab (kein Dangling).
    std::shared_ptr<Impl> impl_;
};

}  // namespace fountainer
