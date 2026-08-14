#include <fountainer/network/connection_manager.hpp>

#include <fountainer/logging/logger.hpp>

namespace fountainer::network
{

namespace
{

// Authentifizierungsfehler (falsche CA, abgelehntes Zertifikat) sind meist
// permanent — langsamer Retry statt Endlosschleife, sonst fuellt der Client
// die Auth-Failure-Strikes des Geraets.
constexpr std::chrono::seconds kAuthRetryDelay{300};

} // namespace

ConnectionManager::ConnectionManager(
    boost::asio::io_context& io,
    security::TlsContext& tls,
    const Config& config,
    protocol::IProtocolHandler& protocol)
    : io_(io)
    , tls_(tls)
    , config_(config)
    , protocol_(protocol)
    , reconnect_timer_(io)
    , backoff_(
          config.connection.reconnect_initial,
          config.connection.reconnect_max)
{
}

void ConnectionManager::start()
{
    stopping_ = false;

    begin_connect();
}

void ConnectionManager::stop()
{
    if (stopping_)
    {
        return;
    }

    stopping_ = true;

    reconnect_timer_.cancel();
    waiting_for_reconnect_ = false;

    if (client_)
    {
        client_->disconnect();
    }
}

void ConnectionManager::begin_connect()
{
    waiting_for_reconnect_ = false;
    last_error_ = ConnectionErrorClass::Temporary;

    WssClientOptions options;
    options.subprotocol = config_.device.subprotocol;
    options.connect_timeout = config_.connection.connect_timeout;
    options.verify_hostname = config_.tls.verify_hostname;

    client_ = std::make_shared<WssClient>(
        io_, tls_.context(), std::move(options));

    client_->set_connected_handler(
        [this]
        {
            handle_connected();
        });

    client_->set_disconnected_handler(
        [this]
        {
            handle_disconnected();
        });

    client_->set_error_handler(
        [this](ConnectionErrorClass error_class, const std::string& error)
        {
            handle_error(error_class, error);
        });

    client_->set_message_handler(
        [this](std::string_view message)
        {
            protocol_.on_message(message);
        });

    client_->connect(
        config_.device.host,
        config_.device.port,
        config_.device.path);
}

void ConnectionManager::handle_connected()
{
    backoff_.reset();

    session_connected_ = true;

    protocol_.on_connected();
}

void ConnectionManager::handle_error(
    ConnectionErrorClass error_class,
    const std::string& /*error*/)
{
    // Nur merken — die Reconnect-Entscheidung faellt zentral in
    // handle_disconnected(), das auf jeden Fehler folgt.
    last_error_ = error_class;
}

void ConnectionManager::handle_disconnected()
{
    const bool was_connected = session_connected_;

    session_connected_ = false;

    if (was_connected)
    {
        protocol_.on_disconnected();
    }

    if (stopping_)
    {
        return;
    }

    switch (last_error_)
    {
    case ConnectionErrorClass::Temporary:
    case ConnectionErrorClass::Protocol:
        if (!config_.connection.auto_reconnect)
        {
            log::info(
                "CONNECTION",
                "auto_reconnect disabled, stopping");

            if (terminate_handler_)
            {
                terminate_handler_(0);
            }

            return;
        }

        schedule_reconnect(backoff_.next());

        return;

    case ConnectionErrorClass::Authentication:
        log::warn(
            "CONNECTION",
            "authentication error, retrying slowly");

        schedule_reconnect(kAuthRetryDelay);

        return;

    case ConnectionErrorClass::Configuration:
    case ConnectionErrorClass::Fatal:
        log::error(
            "CONNECTION",
            "permanent error (" +
                std::string(to_string(last_error_)) + "), giving up");

        if (terminate_handler_)
        {
            terminate_handler_(1);
        }

        return;
    }
}

void ConnectionManager::schedule_reconnect(std::chrono::seconds delay)
{
    waiting_for_reconnect_ = true;

    log::info(
        "CONNECTION",
        "reconnect in " + std::to_string(delay.count()) + " seconds");

    reconnect_timer_.expires_after(delay);

    reconnect_timer_.async_wait(
        [this](const boost::system::error_code& ec)
        {
            if (ec || stopping_)
            {
                return;
            }

            begin_connect();
        });
}

ConnectionState ConnectionManager::state() const
{
    if (waiting_for_reconnect_)
    {
        return ConnectionState::ReconnectWait;
    }

    if (client_)
    {
        return client_->state();
    }

    return ConnectionState::Disconnected;
}

bool ConnectionManager::send(std::string message)
{
    if (!client_)
    {
        return false;
    }

    return client_->send(std::move(message));
}

void ConnectionManager::set_terminate_handler(TerminateHandler handler)
{
    terminate_handler_ = std::move(handler);
}

} // namespace fountainer::network
