// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// fountainer::Client — die High-Level-Fassade (Konzept §8).
//
//   Client client{Endpoint{"192.0.2.10", 4443, "/ws"}};
//   client.security().set_tls(TlsCredentials::mutual_tls(ca, crt, key,
//       EndpointIdentityPolicy::VerifyCertificateChainOnly));
//   client.security().set_hmac(*HmacCredentials::from_file("1", "dev.hmac"));
//   auto info = client.connect();          // Erfolg == Fountain RUNNING
//   auto p = client.datapoints().read(dp::Fon_Current_Pressure);
//
// connect() gilt erst als erfolgreich, wenn die Fountain-Session RUNNING
// erreicht hat — ein WSS-Handshake allein reicht nicht, weil die Firmware
// Control-Nachrichten davor ignoriert (§8.2).
//
// Threading: Der Client besitzt einen eigenen IO-Thread. Synchrone Methoden
// (connect, read, write, ...) blockieren und duerfen deshalb nicht aus
// Callbacks gerufen werden — dort stehen die async_-Varianten der Services
// zur Verfuegung. Event-/Subscription-Callbacks laufen auf dem IO-Thread und
// muessen kurz bleiben.
//
// Lebensdauer: Subscriptions (EventBus, DatapointManager) vor dem Client
// zerstoeren bzw. per RAII in kuerzerlebigen Scopes halten.
#pragma once

#include <memory>

#include <fountainer/client_options.hpp>
#include <fountainer/commands.hpp>
#include <fountainer/connection.hpp>
#include <fountainer/datapoints/manager.hpp>
#include <fountainer/datapoints/poller.hpp>
#include <fountainer/endpoint.hpp>
#include <fountainer/events.hpp>
#include <fountainer/logs.hpp>
#include <fountainer/maintenance.hpp>
#include <fountainer/protocol/ota_policy.hpp>
#include <fountainer/security.hpp>
#include <fountainer/transport/text_transport.hpp>

namespace fountainer {

// Escape-Hatch (Konzept §8.1): rohe Requests fuer Werkzeuge/Tests. Bewusst
// nicht die Default-API.
class RawProtocol {
public:
    // Bruecken zur Session bzw. zum IO-Thread (siehe service_binding.hpp);
    // SendFn sendet (Typ, Body) ohne Antworterwartung.
    using SubmitFn = detail::SubmitFn;
    using SendFn = std::function<void(std::string, nlohmann::json)>;
    using BlockingRunner = detail::BlockingRunner;

    // Ungebunden; nutzbar erst nach bind() durch den Client.
    RawProtocol() = default;
    // Verdrahtung durch den Client (nicht fuer Anwendungscode).
    void bind(SubmitFn submit, SendFn send, BlockingRunner runner);

    // Beliebigen Request ueber den Dispatcher senden; der Handler kommt genau
    // einmal auf dem IO-Thread (Antwort oder Fehler wie Timeout/NotConnected).
    void async_request(protocol::RequestSpec spec, protocol::ResponseHandler handler);
    // Synchron (nicht vom IO-Thread): liefert die komplette Antwortnachricht.
    // Ungebunden -> Internal, unbekannter Typ -> UnexpectedMessage.
    Result<nlohmann::json> request(protocol::RequestSpec spec);

    // Fire-and-forget fuer Typen ohne definierte Antwort (META request=false).
    void send(std::string type, nlohmann::json body);

private:
    SubmitFn submit_;
    SendFn send_;
    BlockingRunner runner_;
};

// Ein Client pro Geraeteverbindung: besitzt IO-Thread, Transport, Session
// und alle Domaenen-Services. Nicht kopierbar; die von den Gettern
// gelieferten Referenzen gelten, solange der Client lebt (auch ueber
// Reconnects und ein Verschieben des Clients hinweg).
class Client {
public:
    // Completions der async_-Lebenszyklusmethoden; laufen auf dem IO-Thread.
    using ConnectCompletion = std::function<void(Result<ConnectionInfo>)>;
    using VoidCompletion = std::function<void(Result<void>)>;

    class Builder;

    // Startet den IO-Thread, baut aber noch keine Verbindung auf.
    explicit Client(Endpoint endpoint);
    // Trennt eine bestehende Verbindung und beendet den IO-Thread.
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    // Verschieben uebertraegt IO-Thread und Services. Ein wegverschobener
    // Client darf nur noch zerstoert oder neu zugewiesen werden.
    Client(Client&&) noexcept;
    // Trennt und beendet zuvor den bisher gehaltenen Client.
    Client& operator=(Client&&) noexcept;

    // Builder-Variante fuer immutable Konfiguration (Konzept §8.3):
    //   auto client = Client::builder(endpoint)
    //                     .with_tls(...).with_hmac(...).build();
    static Builder builder(Endpoint endpoint);

    // TLS/HMAC-Konfiguration; waehrend einer Verbindung gesperrt (set_* liefert
    // dann InvalidState).
    SecurityConfiguration& security() noexcept;
    // Laufzeitoptionen; Aenderungen wirken ab der naechsten Verbindungsrunde
    // (enable_test_commands sofort).
    ClientOptions& options() noexcept;

    // Nur fuer Backend-/Sonderfaelle; Default ist NoUpdatePolicy.
    void set_ota_policy(std::shared_ptr<protocol::OtaPolicy> policy);

    // Eigener Transport statt WssTransport (Unit-Tests ohne Netz, Backend
    // ueber akzeptierten Verbindungen). Mit Factory entfaellt die TLS-
    // Pflicht in security().validate(); HMAC bleibt Pflicht.
    void set_transport_factory(transport::DialerFactory factory);

    // --- Lebenszyklus ---
    // Blockiert bis Fountain-RUNNING oder Fehler. Bereits Ready ⇒ liefert sofort
    // die aktuelle ConnectionInfo. Ein Fehler beim ERSTEN Verbindungsaufbau
    // wird gemeldet und nicht automatisch wiederholt; Auto-Reconnect greift
    // erst nach einem erfolgreichen connect(). Vom IO-Thread: InvalidState.
    Result<ConnectionInfo> connect();
    // Wie connect(), Completion laeuft auf dem IO-Thread.
    void async_connect(ConnectCompletion completion);

    // Wartet, bis die Verbindung tatsaechlich geschlossen ist; stoppt Poller
    // und Reconnect. Vom IO-Thread: InvalidState.
    Result<void> disconnect();
    // Completion (darf leer sein) kommt, wenn die Verbindung zu ist.
    void async_disconnect(VoidCompletion completion);

    // Thread-sicher lesbar (atomarer Zustand bzw. Mutex).

    // Aktueller Verbindungszustand.
    [[nodiscard]] ClientState state() const noexcept;
    // Kurzform fuer state() == ClientState::Ready.
    [[nodiscard]] bool ready() const noexcept;
    // Geraeteidentitaet der letzten erfolgreichen Verbindung (bleibt nach
    // dem Trennen stehen; nullopt vor dem ersten Ready).
    [[nodiscard]] std::optional<ConnectionInfo> connection_info() const;

    // --- Domaenen-Services ---
    // Zugriff auf die vom Client besessenen und an Session/IO-Thread
    // gebundenen Services.

    // Datenpunkte lesen/schreiben/abonnieren, inklusive Cache.
    DatapointManager& datapoints() noexcept;
    // Zyklisches Abfragen von Datenpunkten und Keepalive.
    DatapointPoller& polling() noexcept;
    // Geraetekommandos.
    CommandService& commands() noexcept;
    // Abruf der Geraetelogs.
    LogService& logs() noexcept;
    // Wartungs- und Diagnoseoperationen.
    MaintenanceService& maintenance() noexcept;
    // Spontane Geraeteereignisse und Zustandswechsel.
    EventBus& events() noexcept;
    // Rohe Protokoll-Requests fuer Werkzeuge/Tests.
    RawProtocol& raw() noexcept;

    // Momentaufnahme der Dispatcher-Zaehler der aktuellen Session (ohne
    // Session: alles 0). Springt kurz auf den IO-Thread.
    [[nodiscard]] protocol::DispatcherMetrics metrics() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Fluent-Konfiguration; build() validiert und liefert Fehler als Wert.
class Client::Builder {
public:
    // Ueblicher Einstieg ist Client::builder(endpoint).
    explicit Builder(Endpoint endpoint) : endpoint_(std::move(endpoint)) {}

    // Alle with_*-Methoden sammeln nur; geprueft wird in build().

    // TLS-Credentials (CA, Client-Zertifikat, Schluessel, Identitaetspolicy).
    Builder& with_tls(TlsCredentials credentials);
    // KID und HMAC-Schluessel fuer den Fountain-Handshake.
    Builder& with_hmac(HmacCredentials credentials);
    // Ersetzt den aus with_hmac() abgeleiteten FixedCredentialProvider.
    Builder& with_credential_provider(std::shared_ptr<CredentialProvider> provider);
    // Erwartete device_id aus dem hello; leer = keine Pruefung.
    Builder& with_expected_device(std::string device_id);
    // Ersetzt die kompletten Laufzeitoptionen.
    Builder& with_options(ClientOptions options);
    // Setzt nur options.reconnect; gilt unabhaengig von der Reihenfolge
    // gegenueber with_options().
    Builder& with_reconnect(ReconnectPolicy policy);
    // OTA-Policy der Session; ohne Aufruf gilt deren Vorgabe.
    Builder& with_ota_policy(std::shared_ptr<protocol::OtaPolicy> policy);
    // Eigener Transport (Tests/Backend); dann ist TLS nicht Pflicht.
    Builder& with_transport_factory(transport::DialerFactory factory);

    // Erst hier werden Dateien geprueft — Konfigurationsfehler kommen als
    // Result, nicht erst beim connect().
    [[nodiscard]] Result<Client> build();

private:
    Endpoint endpoint_;
    std::optional<TlsCredentials> tls_;
    std::optional<HmacCredentials> hmac_;
    std::shared_ptr<CredentialProvider> provider_;
    std::string expected_device_;
    std::optional<ClientOptions> options_;
    std::optional<ReconnectPolicy> reconnect_;
    std::shared_ptr<protocol::OtaPolicy> ota_;
    transport::DialerFactory transport_factory_;
};

}  // namespace fountainer
