// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// fountainer::Client — the high-level facade (concept §8).
// connect() only succeeds once the Fountain session has reached RUNNING
// (§8.2). Threading: own IO thread; synchronous methods block and must not
// be called from callbacks (use the async_ variants there). Callbacks run
// on the IO thread and must stay short. Destroy subscriptions before the
// client.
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

// Escape hatch (concept §8.1): raw requests for tools/tests.
class RawProtocol {
public:
    using SubmitFn = detail::SubmitFn;
    using SendFn = std::function<void(std::string, nlohmann::json)>;
    using BlockingRunner = detail::BlockingRunner;

    RawProtocol() = default;
    void bind(SubmitFn submit, SendFn send, BlockingRunner runner);

    // The handler is invoked exactly once, on the IO thread.
    void async_request(protocol::RequestSpec spec, protocol::ResponseHandler handler);
    // Synchronous (not from the IO thread): returns the complete response
    // message. Unbound -> Internal, unknown type -> UnexpectedMessage.
    Result<nlohmann::json> request(protocol::RequestSpec spec);

    // Fire-and-forget for types with no defined response (META request=false).
    void send(std::string type, nlohmann::json body);

private:
    SubmitFn submit_;
    SendFn send_;
    BlockingRunner runner_;
};

// Non-copyable; the references returned by the getters stay valid as long as
// the client lives (including across reconnects and moves).
class Client {
public:
    // Completions of the async_ lifecycle methods; run on the IO thread.
    using ConnectCompletion = std::function<void(Result<ConnectionInfo>)>;
    using VoidCompletion = std::function<void(Result<void>)>;

    class Builder;

    // Starts the IO thread but does not connect yet.
    explicit Client(Endpoint endpoint);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    // Once moved from, only destroy or reassign.
    Client(Client&&) noexcept;
    Client& operator=(Client&&) noexcept;

    static Builder builder(Endpoint endpoint);

    // Locked while connected (set_* then returns InvalidState).
    SecurityConfiguration& security() noexcept;
    // Applies from the next connection attempt (enable_test_commands at once).
    ClientOptions& options() noexcept;

    // Only for backend/special cases; the default is NoUpdatePolicy.
    void set_ota_policy(std::shared_ptr<protocol::OtaPolicy> policy);

    // Custom transport (tests, backend). This lifts the TLS requirement in
    // security().validate(); HMAC remains mandatory.
    void set_transport_factory(transport::DialerFactory factory);

    // Blocks until Fountain RUNNING or an error; already Ready ⇒ returns at
    // once. A failure of the FIRST attempt is not retried (auto-reconnect only
    // after a successful connect()). From the IO thread: InvalidState.
    Result<ConnectionInfo> connect();
    void async_connect(ConnectCompletion completion);

    // Waits until the connection is actually closed; stops poller and
    // reconnect. From the IO thread: InvalidState.
    Result<void> disconnect();
    // Completion may be empty.
    void async_disconnect(VoidCompletion completion);

    // Thread-safe to read (atomic state or mutex).

    [[nodiscard]] ClientState state() const noexcept;
    [[nodiscard]] bool ready() const noexcept;
    // Persists after disconnecting; nullopt before the first Ready.
    [[nodiscard]] std::optional<ConnectionInfo> connection_info() const;

    DatapointManager& datapoints() noexcept;
    DatapointPoller& polling() noexcept;
    CommandService& commands() noexcept;
    LogService& logs() noexcept;
    MaintenanceService& maintenance() noexcept;
    EventBus& events() noexcept;
    RawProtocol& raw() noexcept;

    // All 0 without a session. Hops briefly onto the IO thread.
    [[nodiscard]] protocol::DispatcherMetrics metrics() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Fluent configuration; build() validates and returns errors as values.
class Client::Builder {
public:
    explicit Builder(Endpoint endpoint) : endpoint_(std::move(endpoint)) {}

    Builder& with_tls(TlsCredentials credentials);
    Builder& with_hmac(HmacCredentials credentials);
    // Replaces the FixedCredentialProvider derived from with_hmac().
    Builder& with_credential_provider(std::shared_ptr<CredentialProvider> provider);
    // Expected device_id from the hello; empty = no check.
    Builder& with_expected_device(std::string device_id);
    Builder& with_options(ClientOptions options);
    // Applies regardless of the order relative to with_options().
    Builder& with_reconnect(ReconnectPolicy policy);
    Builder& with_ota_policy(std::shared_ptr<protocol::OtaPolicy> policy);
    Builder& with_transport_factory(transport::DialerFactory factory);

    // Files are only checked here; errors come back as a Result.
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
