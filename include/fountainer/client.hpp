// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// fountainer::Client — die High-Level-Fassade (Konzept §8).
//
//   Client client{Endpoint{"192.168.1.51", 4443, "/ws"}};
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
    using SubmitFn =
        std::function<void(protocol::RequestSpec, protocol::ResponseHandler)>;
    using SendFn = std::function<void(std::string, nlohmann::json)>;
    using BlockingRunner = std::function<Status(std::function<void()>)>;

    RawProtocol() = default;
    void bind(SubmitFn submit, SendFn send, BlockingRunner runner);

    void async_request(protocol::RequestSpec spec, protocol::ResponseHandler handler);
    Result<nlohmann::json> request(protocol::RequestSpec spec);

    // Fire-and-forget fuer Typen ohne definierte Antwort (META request=false).
    void send(std::string type, nlohmann::json body);

private:
    SubmitFn submit_;
    SendFn send_;
    BlockingRunner runner_;
};

class Client {
public:
    using ConnectCompletion = std::function<void(Result<ConnectionInfo>)>;
    using VoidCompletion = std::function<void(Result<void>)>;

    class Builder;

    explicit Client(Endpoint endpoint);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    Client(Client&&) noexcept;
    Client& operator=(Client&&) noexcept;

    // Builder-Variante fuer immutable Konfiguration (Konzept §8.3):
    //   auto client = Client::builder(endpoint)
    //                     .with_tls(...).with_hmac(...).build();
    static Builder builder(Endpoint endpoint);

    SecurityConfiguration& security() noexcept;
    ClientOptions& options() noexcept;

    // Nur fuer Backend-/Sonderfaelle; Default ist NoUpdatePolicy.
    void set_ota_policy(std::shared_ptr<protocol::OtaPolicy> policy);

    // Eigener Transport statt WssTransport (Unit-Tests ohne Netz, Backend
    // ueber akzeptierten Verbindungen). Mit Factory entfaellt die TLS-
    // Pflicht in security().validate(); HMAC bleibt Pflicht.
    void set_transport_factory(transport::DialerFactory factory);

    // --- Lebenszyklus ---
    // Bereits Ready ⇒ liefert sofort die aktuelle ConnectionInfo.
    Result<ConnectionInfo> connect();
    void async_connect(ConnectCompletion completion);

    // Wartet, bis die Verbindung tatsaechlich geschlossen ist.
    Result<void> disconnect();
    void async_disconnect(VoidCompletion completion);

    [[nodiscard]] ClientState state() const noexcept;
    [[nodiscard]] bool ready() const noexcept;
    [[nodiscard]] std::optional<ConnectionInfo> connection_info() const;

    // --- Domaenen-Services ---
    DatapointManager& datapoints() noexcept;
    DatapointPoller& polling() noexcept;
    CommandService& commands() noexcept;
    LogService& logs() noexcept;
    MaintenanceService& maintenance() noexcept;
    EventBus& events() noexcept;
    RawProtocol& raw() noexcept;

    [[nodiscard]] protocol::DispatcherMetrics metrics() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Fluent-Konfiguration; build() validiert und liefert Fehler als Wert.
class Client::Builder {
public:
    explicit Builder(Endpoint endpoint) : endpoint_(std::move(endpoint)) {}

    Builder& with_tls(TlsCredentials credentials);
    Builder& with_hmac(HmacCredentials credentials);
    Builder& with_credential_provider(std::shared_ptr<CredentialProvider> provider);
    Builder& with_expected_device(std::string device_id);
    Builder& with_options(ClientOptions options);
    Builder& with_reconnect(ReconnectPolicy policy);
    Builder& with_ota_policy(std::shared_ptr<protocol::OtaPolicy> policy);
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
