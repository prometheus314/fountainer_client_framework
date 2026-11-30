// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementation of the client facade: IO thread, connection setup,
// reconnect backoff, service wiring, builder.
#include "fountainer/client.hpp"

#include <atomic>
#include <condition_variable>
#include <future>
#include <mutex>
#include <random>
#include <thread>
#include <utility>
#include <vector>

#include "fountainer/detail/sync_wait.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>

#include "fountainer/logging/logger.hpp"
#include "fountainer/protocol/fountain_messages.hpp"
#include "fountainer/protocol/session.hpp"
#include "fountainer/transport/wss_transport.hpp"

namespace fountainer {

namespace asio = boost::asio;

namespace {

constexpr const char* kLogCat = "CLIENT";

// Drives session deadlines and the poller; 100 ms is fine enough for 250 ms
// realtime polling and coarse enough to go unnoticed when idle.
constexpr std::chrono::milliseconds kTickInterval{100};

}  // namespace

// --- RawProtocol ---

void RawProtocol::bind(SubmitFn submit, SendFn send, BlockingRunner runner)
{
    submit_ = std::move(submit);
    send_ = std::move(send);
    runner_ = std::move(runner);
}

void RawProtocol::send(std::string type, nlohmann::json body)
{
    // An unknown type would otherwise make build_message() throw on the IO
    // thread (std::terminate).
    if (!send_) {
        log::warn(kLogCat, "raw send dropped: not bound to a client");
        return;
    }
    if (protocol::find_meta(type) == nullptr) {
        log::warn(kLogCat, "raw send dropped: unknown message type '" + type + "'");
        return;
    }
    send_(std::move(type), std::move(body));
}

void RawProtocol::async_request(protocol::RequestSpec spec,
                                protocol::ResponseHandler handler)
{
    // Without bind() there is no session: report an error via the handler
    // instead of std::bad_function_call.
    if (!submit_) {
        if (handler) {
            handler(fail(make_error(ErrorDomain::Internal, ErrorCode::InvalidState,
                                    "raw protocol is not bound to a client")));
        }
        return;
    }
    submit_(std::move(spec), std::move(handler));
}

Result<nlohmann::json> RawProtocol::request(protocol::RequestSpec spec)
{
    return detail::sync_wait<nlohmann::json>(
        runner_,
        [this, spec = std::move(spec)](
            std::function<void(Result<nlohmann::json>)> done) mutable {
            submit_(std::move(spec), std::move(done));
        });
}

// --- Client::Impl ---

// Owns the io_context and the single IO thread; transport, session, timer
// and the completion lists are touched exclusively there (all methods
// except shutdown() run on the IO thread). Only state (atomic) and info
// (under info_mutex) are readable from other threads. The lambdas hold
// this raw — Impl keeps its address when the client is moved.
struct Client::Impl {
    Endpoint endpoint;
    ClientOptions options{};
    SecurityConfiguration security{};
    std::shared_ptr<protocol::OtaPolicy> ota_policy;

    asio::io_context io;
    asio::executor_work_guard<asio::io_context::executor_type> work_guard;
    std::thread io_thread;
    std::thread::id io_thread_id;

    transport::DialerFactory transport_factory;           // empty: WssTransport
    transport::TransportPtr transport;                    // open connection
    std::shared_ptr<transport::ITransportDialer> dialer;  // attempt in progress
    std::unique_ptr<protocol::ControllerSession> session;
    asio::steady_timer tick_timer;
    asio::steady_timer reconnect_timer;

    std::atomic<ClientState> state{ClientState::Disconnected};
    mutable std::mutex info_mutex;
    std::optional<ConnectionInfo> info;

    std::vector<ConnectCompletion> connect_completions;    // IO thread only
    std::vector<std::function<void()>> disconnect_waiters;  // IO thread only
    std::chrono::seconds current_backoff{0};
    bool user_disconnect = false;
    bool was_ready = false;               // reconnect only after first Ready
    std::optional<Error> session_failure; // last handshake/auth cause
    std::mt19937 rng{std::random_device{}()};

    DatapointManager datapoints;
    DatapointPoller poller;
    CommandService commands;
    LogService logs;
    MaintenanceService maintenance;
    EventBus events;
    RawProtocol raw;

    // Waits for the thread ID via a promise so the "am I the IO thread?"
    // checks are correct from the first call on.
    explicit Impl(Endpoint ep)
        : endpoint(std::move(ep)),
          work_guard(asio::make_work_guard(io)),
          tick_timer(io),
          reconnect_timer(io),
          poller(datapoints)
    {
        std::promise<std::thread::id> thread_id;
        io_thread = std::thread([this, &thread_id] {
            thread_id.set_value(std::this_thread::get_id());
            io.run();
        });
        io_thread_id = thread_id.get_future().get();
        wire_services();
    }

    // Must not run on the IO thread: shutdown() waits for work that has to
    // be executed there.
    ~Impl()
    {
        shutdown();
        work_guard.reset();
        io.stop();
        if (io_thread.joinable()) io_thread.join();
    }

    // --- Service wiring ---

    void wire_services()
    {
        // The handler always runs on the IO thread; without a session,
        // NotConnected immediately.
        auto submit = [this](protocol::RequestSpec spec,
                             protocol::ResponseHandler handler) {
            asio::post(io, [this, spec = std::move(spec),
                            handler = std::move(handler)]() mutable {
                if (!session) {
                    handler(fail(make_error(ErrorDomain::Disconnected,
                                            ErrorCode::NotConnected,
                                            "client is not connected")));
                    return;
                }
                session->request(std::move(spec), std::move(handler));
            });
        };

        // Rejected from the IO thread itself, because the caller would then
        // wait for a completion that only this thread can deliver.
        auto runner = [this](std::function<void()> work) -> Status {
            if (std::this_thread::get_id() == io_thread_id) {
                return fail(make_error(
                    ErrorDomain::Internal, ErrorCode::InvalidState,
                    "blocking API called from the client IO thread — use the "
                    "async_* variants inside callbacks"));
            }
            asio::post(io, std::move(work));
            return ok();
        };

        // Fire-and-forget: without a session the message is dropped without
        // feedback.
        auto send = [this](std::string type, nlohmann::json body) {
            asio::post(io, [this, type = std::move(type), body = std::move(body)] {
                if (session) session->send_message(type, body);
            });
        };

        // enable_test_commands is read fresh from the options on every
        // call.
        datapoints.bind(submit, runner);
        commands.bind(submit, runner);
        logs.bind(submit, runner, datapoints);
        maintenance.bind(datapoints, commands,
                         [this] { return options.enable_test_commands; });
        raw.bind(submit, std::move(send), runner);
    }

    // --- State ---

    // Publishes synchronously on the EventBus, so the handlers run on the
    // IO thread. Same state = no-op.
    void enter_state(ClientState next, std::optional<ConnectionInfo> ready_info,
                     std::optional<Error> cause)
    {
        const ClientState previous = state.exchange(next);
        if (previous == next) return;
        log::debug(kLogCat, std::string(to_string(previous)) + " -> " +
                                std::string(to_string(next)));
        ConnectionStateChange change;
        change.previous = previous;
        change.current = next;
        change.info = std::move(ready_info);
        change.cause = std::move(cause);
        events.publish(change);
    }

    // --- Connection setup (IO thread) ---

    // completion may be empty (automatic reconnect). Every completion is
    // served exactly once: immediately (Ready, configuration error) or
    // via complete_connect().
    void begin_connect(ConnectCompletion completion)
    {
        const ClientState current = state.load();

        // Already connected ⇒ respond immediately instead of silently
        // queueing the completion (would never have fired -> deadlock).
        if (current == ClientState::Ready) {
            // While a disconnect() is in progress, "connected" is merely a
            // transitional state: do not report it as success.
            if (user_disconnect) {
                if (completion) {
                    completion(fail(make_error(ErrorDomain::Internal,
                                               ErrorCode::InvalidState,
                                               "disconnect in progress")));
                }
                return;
            }
            if (completion) completion(Result<ConnectionInfo>(*info_copy()));
            return;
        }
        if (completion) connect_completions.push_back(std::move(completion));
        if (current != ClientState::Disconnected &&
            current != ClientState::Reconnecting) {
            return;   // attempt running; completion joins the same round
        }
        // A manual connect() during the backoff replaces the timer.
        reconnect_timer.cancel();

        // A configuration error goes through handle_connection_lost(): release
        // the lock, set the state and - if the round came from the reconnect
        // timer - schedule the next attempt instead of hanging in Reconnecting.
        // New round: an earlier disconnect() no longer applies, otherwise
        // a configuration error would be reported as "cancelled".
        user_disconnect = false;
        if (auto status = security.validate(!transport_factory); !status) {
            handle_connection_lost(status.error());
            return;
        }
        security.lock();
        session_failure.reset();
        // A fresh session per connection round — the configuration
        // (credentials, KID, OTA policy) may have changed between
        // connections.
        session.reset();

        // If building the dialer fails, the round ends like a connection loss -
        // otherwise the security configuration would stay locked although
        // nothing is connected.
        auto opened_dialer = make_dialer();
        if (!opened_dialer) {
            handle_connection_lost(opened_dialer.error());
            return;
        }

        ensure_session();
        enter_state(ClientState::Resolving, std::nullopt, std::nullopt);
        dialer = std::move(*opened_dialer);

        // The transport reports no intermediate phases: the state stays
        // Resolving until the WebSocket is open. attempt keeps the dialer
        // alive even after dialer has been cleared in the completion.
        dialer->async_open([this, attempt = dialer](
                               Result<transport::TransportPtr> opened) {
            on_dial_finished(std::move(opened));
        });
    }

    std::optional<ConnectionInfo> info_copy() const
    {
        std::lock_guard lock(info_mutex);
        return info;
    }

    void on_dial_finished(Result<transport::TransportPtr> opened)
    {
        dialer.reset();
        if (!opened) {
            handle_connection_lost(opened.error());
            return;
        }
        transport = std::move(*opened);
        transport->set_receive_handler(
            [this](std::string_view frame) { session->on_text(frame); });
        transport->set_close_handler(
            [this](Error error) { handle_transport_closed(std::move(error)); });

        enter_state(ClientState::FountainHandshaking, std::nullopt, std::nullopt);
        session->on_transport_open();
        arm_tick();
    }

    // With a factory the dialer comes from outside and is given a post()
    // function for the IO thread.
    Result<std::shared_ptr<transport::ITransportDialer>> make_dialer()
    {
        if (transport_factory) {
            auto custom = transport_factory(
                [this](std::function<void()> work) { asio::post(io, std::move(work)); });
            if (!custom) {
                return fail(internal_error("transport factory returned no dialer"));
            }
            return custom;
        }
        auto ssl = transport::make_ssl_context(*security.tls());
        if (!ssl) return fail(ssl.error());

        transport::WssOptions wss_options;
        wss_options.connect_timeout = options.connect_timeout;
        wss_options.idle_timeout = options.transport_idle_timeout;
        return std::static_pointer_cast<transport::ITransportDialer>(
            transport::WssTransport::create(io.get_executor(), *ssl, endpoint,
                                            security.tls()->identity_policy(),
                                            wss_options));
    }

    void ensure_session()
    {
        if (session) return;

        protocol::ControllerSessionConfig config;
        config.credentials = security.credentials();
        config.expected_device_id = security.expected_device_id();
        config.ota_policy = ota_policy;
        config.handshake_timeout = options.handshake_timeout;
        config.default_request_timeout = options.default_request_timeout;
        config.budget = options.rate_budget;

        session = std::make_unique<protocol::ControllerSession>(
            std::move(config),
            // A later send error is only logged; the request then runs
            // into its timeout or the connection abort.
            [this](std::string frame) {
                if (!transport || !transport->is_open()) return false;
                transport->async_send(std::move(frame), [](Status sent) {
                    if (!sent) {
                        log::debug(kLogCat, "send failed: " + sent.error().to_string());
                    }
                });
                return true;
            },
            [this](std::uint16_t code, std::string reason) {
                if (transport) transport->close(code, std::move(reason));
            });

        protocol::ControllerSession::Callbacks callbacks;
        // State FIRST, then the connect() completions.
        callbacks.on_ready = [this](const ConnectionInfo& ready) {
            {
                std::lock_guard lock(info_mutex);
                info = ready;
            }
            was_ready = true;
            current_backoff = std::chrono::seconds{0};
            enter_state(ClientState::Ready, ready, std::nullopt);
            poller.on_reconnected();
            complete_connect(Result<ConnectionInfo>(ready));
        };
        // Only remember the cause; it is reported in handle_transport_closed()
        // once the transport is actually closed after the error.
        callbacks.on_failed = [this](Error error) { session_failure = error; };
        callbacks.on_dp_report = [this](const nlohmann::json& dp,
                                        std::optional<std::uint32_t> seq) {
            datapoints.ingest_report(dp, DatapointSource::UnsolicitedReport, seq);
        };
        callbacks.on_heartbeat = [this](const Heartbeat& hb) { events.publish(hb); };
        callbacks.on_device_alert = [this](const DeviceAlert& alert) {
            events.publish(alert);
        };
        callbacks.on_ota_status = [this](const OtaStatus& status) {
            events.publish(status);
        };
        callbacks.on_error_report = [this](const ErrorReport& report) {
            events.publish(report);
        };
        callbacks.on_warning = [this](const ProtocolWarning& warning) {
            events.publish(warning);
        };
        callbacks.on_unknown = [this](std::string_view type,
                                      const nlohmann::json& message) {
            events.publish_unknown(type, message);
        };
        session->set_callbacks(std::move(callbacks));
    }

    // The chain ends when the timer is cancelled or no open transport is
    // left; the next connection round restarts it.
    // The poller only runs in the Ready state.
    void arm_tick()
    {
        tick_timer.expires_after(kTickInterval);
        tick_timer.async_wait([this](const boost::system::error_code& ec) {
            if (ec || !transport || !transport->is_open()) return;
            const auto now = protocol::Clock::now();
            session->tick(now);
            if (state.load() == ClientState::Ready) {
                poller.tick(now, session->last_tx());
            }
            arm_tick();
        });
    }

    // --- Connection loss / reconnect (IO thread) ---

    void handle_transport_closed(Error error)
    {
        tick_timer.cancel();
        transport.reset();

        // The session knows the more precise cause (auth_failed, ...).
        const Error cause = session_failure ? *session_failure : error;
        if (session) session->on_transport_closed(cause);
        datapoints.mark_all_stale();

        handle_connection_lost(cause);
    }

    // Common end point for "setup failed" and "connection lost". Waiting
    // connect() completions get an error in either case.
    void handle_connection_lost(Error cause)
    {
        if (user_disconnect) {
            security.unlock();
            enter_state(ClientState::Disconnected, std::nullopt, std::nullopt);
            complete_connect(fail(cancelled_error("connect")));
            complete_disconnect();
            return;
        }

        // A connect() call in progress gets the error directly; the
        // automatic reconnect only kicks in AFTER a successful connect() —
        // errors on the first connection should fail visibly.
        // Order: FIRST set the state, THEN call the completions — otherwise
        // the caller still sees an intermediate state after connect().
        if (!was_ready || !options.reconnect.enabled) {
            security.unlock();
            enter_state(ClientState::Disconnected, std::nullopt, cause);
            complete_connect(fail(std::move(cause)));
            return;
        }

        const std::chrono::seconds delay = next_reconnect_delay(
            cause.domain == ErrorDomain::Authentication);

        log::info(kLogCat, "reconnect in " + std::to_string(delay.count()) +
                               " s (" + cause.to_string() + ")");
        enter_state(ClientState::Reconnecting, std::nullopt, cause);
        complete_connect(fail(std::move(cause)));

        // Start the next attempt without a completion; cancelling the timer
        // (disconnect or manual connect()) ends the chain.
        reconnect_timer.expires_after(delay);
        reconnect_timer.async_wait([this](const boost::system::error_code& ec) {
            if (ec || user_disconnect) return;
            begin_connect(nullptr);
        });
    }

    // Auth errors get the fixed interval (do not fill up the device's auth
    // failure strikes) and do not change the backoff.
    std::chrono::seconds next_reconnect_delay(bool auth_failure)
    {
        std::chrono::seconds delay =
            options.reconnect.next_delay(current_backoff, auth_failure);
        if (auth_failure) return delay;

        current_backoff = delay;
        if (options.reconnect.jitter && delay.count() > 1) {
            std::uniform_int_distribution<long> dist(0, delay.count() / 4);
            delay += std::chrono::seconds(dist(rng));
        }
        return delay;
    }

    // The list is swapped out first so a completion can safely trigger
    // connect() again.
    void complete_connect(Result<ConnectionInfo> result)
    {
        auto completions = std::exchange(connect_completions, {});
        for (auto& completion : completions) completion(result);
    }

    void complete_disconnect()
    {
        auto waiters = std::exchange(disconnect_waiters, {});
        for (auto& waiter : waiters) waiter();
    }

    // --- Shutdown ---

    // done is called once the connection is REALLY closed (not merely once
    // the close has been initiated).
    void request_disconnect(std::function<void()> done)
    {
        user_disconnect = true;
        // New session after disconnect(): the next connect() is a first
        // connection again (report errors instead of silently retrying).
        was_ready = false;
        current_backoff = std::chrono::seconds{0};
        poller.stop();
        reconnect_timer.cancel();
        tick_timer.cancel();

        // Neither transport nor attempt (disconnected or in backoff): done.
        if (!transport && !dialer) {
            security.unlock();
            enter_state(ClientState::Disconnected, std::nullopt, std::nullopt);
            if (done) done();
            return;
        }

        // In both remaining cases done arrives later via
        // handle_connection_lost (user_disconnect) -> complete_disconnect.
        if (done) disconnect_waiters.push_back(std::move(done));
        if (transport) {
            transport->close(transport::kCloseNormal, "client shutdown");
        } else {
            // The open completion then arrives with an error.
            dialer->cancel();
        }
    }

    protocol::DispatcherMetrics current_metrics() const
    {
        return session ? session->metrics() : protocol::DispatcherMetrics{};
    }

    // Only from other threads (never the IO thread — the caller blocks until
    // it has done the posted work). The promise lives on the stack; that is
    // safe because we only return after set_value().
    void shutdown()
    {
        std::promise<void> done;
        asio::post(io, [this, &done] {
            request_disconnect([&done] { done.set_value(); });
        });
        done.get_future().wait();
    }
};

// --- Client ---

Client::Client(Endpoint endpoint) : impl_(std::make_unique<Impl>(std::move(endpoint)))
{
}

// Destructor and moves live here because Impl is only complete in this
// file. A moved-from client no longer has an Impl and may only be
// destroyed or reassigned.
Client::~Client() = default;
Client::Client(Client&&) noexcept = default;
Client& Client::operator=(Client&&) noexcept = default;

Client::Builder Client::builder(Endpoint endpoint)
{
    return Builder{std::move(endpoint)};
}

// No lock: the configuration is read on the IO thread during connection
// setup or the reconnect backoff.
SecurityConfiguration& Client::security() noexcept { return impl_->security; }
ClientOptions& Client::options() noexcept { return impl_->options; }

// Takes effect from the next connection round on, because ensure_session()
// copies the policy into the session.
void Client::set_ota_policy(std::shared_ptr<protocol::OtaPolicy> policy)
{
    impl_->ota_policy = std::move(policy);
}

void Client::set_transport_factory(transport::DialerFactory factory)
{
    impl_->transport_factory = std::move(factory);
}

// The raw Impl pointer is valid because ~Impl joins the IO thread before
// Impl is released.
void Client::async_connect(ConnectCompletion completion)
{
    asio::post(impl_->io, [impl = impl_.get(), completion = std::move(completion)] {
        impl->begin_connect(std::move(completion));
    });
}

Result<ConnectionInfo> Client::connect()
{
    if (std::this_thread::get_id() == impl_->io_thread_id) {
        return fail(make_error(ErrorDomain::Internal, ErrorCode::InvalidState,
                               "connect() must not be called from the IO thread"));
    }

    // Shared via shared_ptr so the completion still has a valid target
    // after the caller has already returned.
    struct Shared {
        std::mutex mutex;
        std::condition_variable cv;
        std::optional<Result<ConnectionInfo>> result;
    };
    auto shared = std::make_shared<Shared>();

    async_connect([shared](Result<ConnectionInfo> value) {
        std::lock_guard lock(shared->mutex);
        shared->result = std::move(value);
        shared->cv.notify_all();
    });

    std::unique_lock lock(shared->mutex);
    shared->cv.wait(lock, [&] { return shared->result.has_value(); });
    return std::move(*shared->result);
}

Result<void> Client::disconnect()
{
    if (std::this_thread::get_id() == impl_->io_thread_id) {
        return fail(make_error(ErrorDomain::Internal, ErrorCode::InvalidState,
                               "disconnect() must not be called from the IO thread"));
    }
    impl_->shutdown();
    return ok();
}

// An empty completion stays empty so that no waiter gets queued.
void Client::async_disconnect(VoidCompletion completion)
{
    asio::post(impl_->io, [impl = impl_.get(), completion = std::move(completion)] {
        impl->request_disconnect(
            completion ? std::function<void()>([completion] { completion(ok()); })
                       : std::function<void()>{});
    });
}

ClientState Client::state() const noexcept { return impl_->state.load(); }
bool Client::ready() const noexcept { return state() == ClientState::Ready; }

// The value is not cleared on disconnect — so it describes the last
// successful connection.
std::optional<ConnectionInfo> Client::connection_info() const
{
    return impl_->info_copy();
}

// The references stay valid as long as the client lives (also across
// reconnects and a move of the client).
DatapointManager& Client::datapoints() noexcept { return impl_->datapoints; }
DatapointPoller& Client::polling() noexcept { return impl_->poller; }
CommandService& Client::commands() noexcept { return impl_->commands; }
LogService& Client::logs() noexcept { return impl_->logs; }
MaintenanceService& Client::maintenance() noexcept { return impl_->maintenance; }
EventBus& Client::events() noexcept { return impl_->events; }
RawProtocol& Client::raw() noexcept { return impl_->raw; }

// --- Client::Builder ---

// The with_* methods only store the value; everything is applied and
// checked only in build().
Client::Builder& Client::Builder::with_tls(TlsCredentials credentials)
{
    tls_ = std::move(credentials);
    return *this;
}

Client::Builder& Client::Builder::with_hmac(HmacCredentials credentials)
{
    hmac_ = std::move(credentials);
    return *this;
}

// build() sets the provider AFTER with_hmac(), so it wins if both are
// given.
Client::Builder& Client::Builder::with_credential_provider(
    std::shared_ptr<CredentialProvider> provider)
{
    provider_ = std::move(provider);
    return *this;
}

Client::Builder& Client::Builder::with_expected_device(std::string device_id)
{
    expected_device_ = std::move(device_id);
    return *this;
}

// A policy set via with_reconnect() stays untouched and wins in
// build().
Client::Builder& Client::Builder::with_options(ClientOptions options)
{
    options_ = std::move(options);
    return *this;
}

Client::Builder& Client::Builder::with_reconnect(ReconnectPolicy policy)
{
    reconnect_ = policy;
    return *this;
}

Client::Builder& Client::Builder::with_ota_policy(
    std::shared_ptr<protocol::OtaPolicy> policy)
{
    ota_ = std::move(policy);
    return *this;
}

Client::Builder& Client::Builder::with_transport_factory(
    transport::DialerFactory factory)
{
    transport_factory_ = std::move(factory);
    return *this;
}

Result<Client> Client::Builder::build()
{
    Client client{endpoint_};

    // ota_, transport_factory_ and, below, tls_/hmac_/provider_ are moved
    // out of the builder — a second build() on the same builder no longer
    // has these parts.
    if (options_) client.options() = *options_;
    if (reconnect_) client.options().reconnect = *reconnect_;
    client.security().set_expected_device_id(expected_device_);
    if (ota_) client.set_ota_policy(std::move(ota_));
    const bool custom_transport = static_cast<bool>(transport_factory_);
    if (custom_transport) client.set_transport_factory(std::move(transport_factory_));

    // Order HMAC before provider: the provider overrides the one derived
    // from the HMAC key.
    if (tls_) {
        if (auto status = client.security().set_tls(std::move(*tls_)); !status) {
            return fail(status.error());
        }
    }
    if (hmac_) {
        if (auto status = client.security().set_hmac(std::move(*hmac_)); !status) {
            return fail(status.error());
        }
    }
    if (provider_) {
        if (auto status =
                client.security().set_credential_provider(std::move(provider_));
            !status) {
            return fail(status.error());
        }
    }

    // Report configuration errors early, not only at connect().
    if (auto status = client.security().validate(!custom_transport); !status) {
        return fail(status.error());
    }
    return client;
}

protocol::DispatcherMetrics Client::metrics() const
{
    // Hop onto the IO thread briefly — the dispatcher containers are not
    // synchronized for access from other threads.
    if (std::this_thread::get_id() == impl_->io_thread_id) {
        return impl_->current_metrics();
    }
    std::promise<protocol::DispatcherMetrics> promise;
    asio::post(impl_->io, [impl = impl_.get(), &promise] {
        promise.set_value(impl->current_metrics());
    });
    return promise.get_future().get();
}

}  // namespace fountainer
