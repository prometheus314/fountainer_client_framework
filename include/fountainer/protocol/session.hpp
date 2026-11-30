// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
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

// Handshake-Fortschritt: Closed (kein Transport oder abgebrochen) ->
// AwaitHello (wartet auf hello des Geraets) -> AwaitProof (hello_ack
// gesendet, wartet auf den ersten signierten Frame) -> Running. Nur in
// Running sendet der Dispatcher Requests.
enum class SessionState { Closed, AwaitHello, AwaitProof, Running };

// Name fuer Logs: "closed", "await_hello", "await_proof", "running".
std::string_view to_string(SessionState state) noexcept;

// Einstellungen einer Session; werden im Konstruktor kopiert und gelten
// fuer alle Verbindungen dieser Instanz.
struct ControllerSessionConfig {
    std::shared_ptr<CredentialProvider> credentials;
    std::string kid = "1";                 // den wir dem Geraet anbieten
    std::string expected_device_id;        // "" = jede Identitaet zulassen
    std::shared_ptr<OtaPolicy> ota_policy; // nullptr = NoUpdatePolicy
    std::chrono::milliseconds handshake_timeout{15000};
    std::chrono::milliseconds default_request_timeout{10000};
    RateBudget budget{};
};

// Zustandsmaschine einer Controller-Verbindung: Handshake, Signieren und
// Verifizieren, Request-Dispatch und Ereignisverteilung. Nicht threadsicher;
// die Instanz bindet intern this und darf deshalb nach der Konstruktion
// nicht kopiert oder verschoben werden. Wiederverwendbar ueber mehrere
// Verbindungen (on_transport_open() setzt den Zustand zurueck).
class ControllerSession {
public:
    // Sendet einen fertigen Textframe; false = konnte nicht gesendet werden.
    using SendFn = std::function<bool(std::string)>;
    // Schliesst den Transport mit WebSocket-Close-Code und Grund.
    using CloseFn = std::function<void(std::uint16_t, std::string)>;
    // Uhr fuer Deadlines und last_tx (in Tests eine Fake-Clock).
    using NowFn = std::function<TimePoint()>;

    // Ereignis-Callbacks; leere Eintraege werden uebersprungen. Aufruf
    // synchron aus on_text()/tick() auf dem Thread der Session.
    struct Callbacks {
        // Fountain RUNNING erreicht — erst DAS ist "verbunden".
        std::function<void(const ConnectionInfo&)> on_ready;
        // Handshake/Authentisierung endgueltig gescheitert.
        std::function<void(Error)> on_failed;
        // NUR unaufgeforderte Reports; Antworten auf dp_read laufen ueber
        // den Dispatcher zum Aufrufer.
        std::function<void(const nlohmann::json& dp, std::optional<std::uint32_t> seq)>
            on_dp_report;
        // Spontane Geraeteereignisse, bereits in Domaenentypen uebersetzt.
        std::function<void(const Heartbeat&)> on_heartbeat;
        std::function<void(const DeviceAlert&)> on_device_alert;
        std::function<void(const OtaStatus&)> on_ota_status;
        std::function<void(const ErrorReport&)> on_error_report;
        // Verworfene/unerwartete Nachricht im Betrieb (nicht fatal).
        std::function<void(const ProtocolWarning&)> on_warning;
        // Nachrichtentyp, der nicht in der META-Tabelle steht; Argumente:
        // Typ und Rohnachricht.
        std::function<void(std::string_view, const nlohmann::json&)> on_unknown;
    };

    // send liefert false, wenn nicht gesendet werden konnte; now = nullptr
    // bedeutet steady_clock::now(). Alle Methoden auf EINEM Thread rufen.
    ControllerSession(ControllerSessionConfig config, SendFn send, CloseFn close,
                      NowFn now = nullptr);

    // Ersetzt alle Callbacks auf einmal; vor on_transport_open() setzen.
    void set_callbacks(Callbacks callbacks);

    // --- Transportereignisse ---
    // Neue Verbindung: frische Nonce/Zaehler, Handshake-Deadline startet.
    void on_transport_open();
    // Verbindung weg: offene Requests scheitern mit error.
    void on_transport_closed(const Error& error);
    // Ein empfangener Textframe. Wirft nie: Muell im Handshake beendet die
    // Session (Close 4000/4004), im Betrieb wird er verworfen (on_warning).
    void on_text(std::string_view frame);

    // Deadlines (Handshake + Requests) pruefen und wartende Requests senden.
    void tick(TimePoint now);

    // --- Anwendung ---
    // Der Handler wird garantiert genau einmal gerufen.
    // Ausserhalb von Running wartet der Request in der Queue, bis die
    // Session laeuft, sein Timeout ablaeuft oder der Transport schliesst.
    void request(RequestSpec spec, ResponseHandler handler);

    // Nachricht ohne Antworterwartung (hello_ack, ota_none, ...).
    // Sendet sofort, am Dispatcher (Queue, Rate-Budget) vorbei und ohne
    // Pruefung von Zustand und Framegroesse; Control-Typen werden signiert.
    // false = Senden fehlgeschlagen. Wirft std::runtime_error bei einem Typ,
    // der nicht in der META-Tabelle steht.
    bool send_message(std::string_view type, const nlohmann::json& body,
                      const std::string& in_reply_to = "");

    // Aktueller Handshake-/Betriebszustand (siehe SessionState).
    [[nodiscard]] SessionState state() const noexcept { return state_; }
    // true, sobald der Handshake abgeschlossen ist (Session-Proof verifiziert).
    [[nodiscard]] bool running() const noexcept
    {
        return state_ == SessionState::Running;
    }
    // Geraeteidentitaet aus dem hello; vollstaendig erst in Running, wird
    // bei jedem on_transport_open() geleert.
    [[nodiscard]] const ConnectionInfo& info() const noexcept { return info_; }
    // Zaehler des internen Dispatchers (ueber alle Verbindungen der Instanz).
    [[nodiscard]] DispatcherMetrics metrics() const { return dispatcher_.metrics(); }

    // Zeitpunkt des zuletzt GESENDETEN Frames — Grundlage fuer den
    // Fountain-Keepalive (das Geraet zaehlt nur empfangene Frames gegen
    // sein 300-s-Idle-Timeout, ein WS-Ping hilft nicht).
    [[nodiscard]] TimePoint last_tx() const noexcept { return last_tx_; }

private:
    // AwaitHello: hello pruefen, Schluessel aufloesen, hello_ack senden.
    void handle_hello(const nlohmann::json& message);
    // AwaitProof: ersten signierten Frame verifizieren -> Running, on_ready.
    void handle_proof(const nlohmann::json& message);
    // already_verified: Signatur und Replay-Zaehler wurden bereits in
    // handle_proof() geprueft (erster signierter Frame nach dem Handshake).
    void dispatch_running(const nlohmann::json& message, bool already_verified = false);
    // Fragt die OtaPolicy und antwortet mit ota_none oder ota_available.
    void answer_ota_check(const nlohmann::json& message);
    // hello ablehnen: hello_ack(accepted=false, reason), Close 4004, error
    // an on_failed.
    void reject_hello(const nlohmann::json& hello, const std::string& reason,
                      Error error);
    // Nicht verarbeitbarer Frame: in Running nur Warnung, sonst Abbruch mit
    // Close 4000 und close_reason.
    void reject_frame(std::string warning, Error error,
                      const std::string& close_reason);
    // Signierten Frame im Betrieb pruefen (MAC + Replay); false = verwerfen.
    bool verify_inbound(const nlohmann::json& message, const std::string& type);
    // Spontanes Ereignis an den passenden Callback geben; false = type ist
    // kein Ereignistyp.
    bool deliver_event(const std::string& type, const nlohmann::json& message);
    // Signiert Control-Typen mit dem naechsten s2c-Zaehler; sonst No-op.
    void sign_if_control(nlohmann::json& message, const MessageMeta* meta);

    // Sendefunktion des Dispatchers: Envelope, Signatur, Groessenpruefung
    // (FrameTooLarge), Senden; liefert die msg_id.
    Result<std::string> encode_and_send(const RequestSpec& spec);
    // Serialisiert und sendet; aktualisiert last_tx_ bei Erfolg.
    bool transmit(const nlohmann::json& message);
    // Zustandswechsel; schaltet das Senden des Dispatchers nur in Running frei.
    void enter(SessionState next);
    // Fataler Fehler (einmalig je Verbindung): offene Requests scheitern,
    // Transport wird mit close_code geschlossen, on_failed gerufen.
    void abort(Error error, std::uint16_t close_code, const std::string& reason);
    // Nicht-fataler Hinweis: Debug-Log und on_warning.
    void warn(std::string reason, std::string type,
              std::optional<std::string> in_reply_to = std::nullopt);
    // Fortlaufende msg_id "s-<n>", pro Verbindung neu ab 1.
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
