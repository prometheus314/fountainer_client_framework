#include <fountainer/network/wss_client.hpp>

#include <boost/asio/ip/address.hpp>
#include <boost/beast/http.hpp>

#include <openssl/ssl.h>

#include <fountainer/logging/logger.hpp>

namespace fountainer::network
{

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;
namespace http = beast::http;

namespace
{

bool is_ip_address(const std::string& host)
{
    boost::system::error_code ec;

    asio::ip::make_address(host, ec);

    return !ec;
}

// TLS-Handshake-Fehler: SSL-Kategorie deutet auf Zertifikats-/
// Authentifizierungsprobleme (falsche CA, abgelehntes Client-Zertifikat),
// alles andere (Timeout, Reset, EOF) ist eher temporaer.
ConnectionErrorClass classify_tls_error(const boost::system::error_code& ec)
{
    if (ec.category() == asio::error::get_ssl_category())
    {
        return ConnectionErrorClass::Authentication;
    }

    return ConnectionErrorClass::Temporary;
}

ConnectionErrorClass classify_ws_error(const boost::system::error_code& ec)
{
    if (ec == beast::error::timeout ||
        ec == asio::error::connection_reset ||
        ec == asio::error::eof ||
        ec == asio::error::operation_aborted)
    {
        return ConnectionErrorClass::Temporary;
    }

    // z. B. Server antwortet ohne WebSocket-Upgrade / falscher Pfad
    if (ec == websocket::condition::handshake_failed)
    {
        return ConnectionErrorClass::Protocol;
    }

    return ConnectionErrorClass::Temporary;
}

} // namespace

WssClient::WssClient(
    asio::io_context& io,
    asio::ssl::context& ssl,
    WssClientOptions options)
    : resolver_(io)
    , ws_(io, ssl)
    , resolve_timer_(io)
    , options_(std::move(options))
{
}

void WssClient::connect(
    std::string host,
    uint16_t port,
    std::string path)
{
    if (state_ != ConnectionState::Disconnected)
    {
        log::warn(
            "NETWORK",
            "connect() ignored, state is " + std::string(to_string(state_)));

        return;
    }

    host_ = std::move(host);
    port_ = port;
    path_ = std::move(path);

    user_disconnect_ = false;
    disconnect_notified_ = false;

    log::info(
        "CONNECTION",
        "connecting to " + host_ + ":" + std::to_string(port_) + path_);

    set_state(ConnectionState::Resolving);

    // Asio-Resolver hat keinen eigenen Timeout — Timer bricht ihn ab
    resolve_timer_.expires_after(options_.connect_timeout);

    resolve_timer_.async_wait(
        [self = shared_from_this()](const boost::system::error_code& ec)
        {
            if (!ec)
            {
                self->resolver_.cancel();
            }
        });

    resolver_.async_resolve(
        host_,
        std::to_string(port_),
        beast::bind_front_handler(
            &WssClient::on_resolve, shared_from_this()));
}

void WssClient::on_resolve(
    const boost::system::error_code& ec,
    asio::ip::tcp::resolver::results_type results)
{
    resolve_timer_.cancel();

    if (ec)
    {
        const bool timed_out = (ec == asio::error::operation_aborted);

        fail(
            ConnectionErrorClass::Temporary,
            timed_out ? "resolve timed out" : "resolve failed",
            ec);

        return;
    }

    set_state(ConnectionState::Connecting);

    beast::get_lowest_layer(ws_).expires_after(options_.connect_timeout);

    beast::get_lowest_layer(ws_).async_connect(
        results,
        beast::bind_front_handler(
            &WssClient::on_connect, shared_from_this()));
}

void WssClient::on_connect(
    const boost::system::error_code& ec,
    const asio::ip::tcp::endpoint& endpoint)
{
    if (ec)
    {
        fail(ConnectionErrorClass::Temporary, "TCP connect failed", ec);

        return;
    }

    log::debug(
        "NETWORK",
        "TCP connected to " + endpoint.address().to_string() + ":" +
            std::to_string(endpoint.port()));

    SSL* const ssl_handle = ws_.next_layer().native_handle();

    const bool host_is_ip = is_ip_address(host_);

    // SNI nur fuer echte Hostnamen (IP-Literale sind dort nicht zulaessig)
    if (!host_is_ip)
    {
        SSL_set_tlsext_host_name(ssl_handle, host_.c_str());
    }

    // "auto": Hostname-Verifikation nur bei Domain-Endpunkten — bei einer
    // IP wird CA-gepinnt ohne Hostname-Check verbunden (DHCP-Geraete-IP)
    const bool verify_host =
        options_.verify_hostname == "on" ||
        (options_.verify_hostname == "auto" && !host_is_ip);

    if (verify_host)
    {
        SSL_set1_host(ssl_handle, host_.c_str());
    }
    else
    {
        log::debug("TLS", "hostname verification off for " + host_);
    }

    set_state(ConnectionState::TlsHandshake);

    beast::get_lowest_layer(ws_).expires_after(options_.connect_timeout);

    ws_.next_layer().async_handshake(
        asio::ssl::stream_base::client,
        beast::bind_front_handler(
            &WssClient::on_tls_handshake, shared_from_this()));
}

void WssClient::on_tls_handshake(const boost::system::error_code& ec)
{
    if (ec)
    {
        fail(classify_tls_error(ec), "TLS handshake failed", ec);

        return;
    }

    log::info("TLS", "server certificate verified, TLS established");

    // Ab hier steuert der WebSocket-Timeout (unten), nicht der TCP-Stream
    beast::get_lowest_layer(ws_).expires_never();

    websocket::stream_base::timeout timeout_options{};
    timeout_options.handshake_timeout = options_.connect_timeout;
    timeout_options.idle_timeout = websocket::stream_base::none();
    timeout_options.keep_alive_pings = false;

    ws_.set_option(timeout_options);

    ws_.read_message_max(kMaxRxFrameSize);

    ws_.set_option(websocket::stream_base::decorator(
        [subprotocol = options_.subprotocol](websocket::request_type& req)
        {
            req.set(http::field::user_agent, "fountainer_client/0.1");

            if (!subprotocol.empty())
            {
                req.set(http::field::sec_websocket_protocol, subprotocol);
            }
        }));

    set_state(ConnectionState::WebSocketHandshake);

    ws_.async_handshake(
        host_ + ":" + std::to_string(port_),
        path_,
        beast::bind_front_handler(
            &WssClient::on_ws_handshake, shared_from_this()));
}

void WssClient::on_ws_handshake(const boost::system::error_code& ec)
{
    if (ec)
    {
        fail(classify_ws_error(ec), "WebSocket handshake failed", ec);

        return;
    }

    log::info("WEBSOCKET", "handshake completed");

    set_state(ConnectionState::Connected);

    log::info("CONNECTION", "connected");

    if (connected_handler_)
    {
        connected_handler_();
    }

    do_read();
}

void WssClient::do_read()
{
    ws_.async_read(
        rx_buffer_,
        beast::bind_front_handler(
            &WssClient::on_read, shared_from_this()));
}

void WssClient::on_read(
    const boost::system::error_code& ec,
    std::size_t bytes_transferred)
{
    if (ec == websocket::error::closed)
    {
        log::warn("CONNECTION", "peer closed connection");

        close_transport();
        set_state(ConnectionState::Disconnected);
        notify_disconnected_once();

        return;
    }

    if (ec)
    {
        if (user_disconnect_)
        {
            // Abbruch durch eigenes disconnect() — kein Fehler
            return;
        }

        fail(ConnectionErrorClass::Temporary, "read failed", ec);

        return;
    }

    if (ws_.got_text())
    {
        const auto data = rx_buffer_.cdata();

        const std::string_view message(
            static_cast<const char*>(data.data()), data.size());

        if (message_handler_)
        {
            message_handler_(message);
        }
    }
    else
    {
        log::warn(
            "WEBSOCKET",
            "binary frame ignored (" +
                std::to_string(bytes_transferred) + " bytes)");
    }

    rx_buffer_.consume(rx_buffer_.size());

    do_read();
}

bool WssClient::send(std::string message)
{
    if (state_ != ConnectionState::Connected)
    {
        log::warn("WEBSOCKET", "send rejected: not connected");

        return false;
    }

    if (message.size() > kMaxTxFrameSize)
    {
        log::error(
            "WEBSOCKET",
            "send rejected: frame too large (" +
                std::to_string(message.size()) + " > " +
                std::to_string(kMaxTxFrameSize) + " bytes)");

        return false;
    }

    if (tx_queue_.size() >= kMaxTxQueue)
    {
        log::error("WEBSOCKET", "send rejected: TX queue full");

        return false;
    }

    tx_queue_.push_back(std::move(message));

    if (!write_active_)
    {
        begin_write();
    }

    return true;
}

void WssClient::begin_write()
{
    write_active_ = true;

    ws_.text(true);

    ws_.async_write(
        asio::buffer(tx_queue_.front()),
        beast::bind_front_handler(
            &WssClient::on_write, shared_from_this()));
}

void WssClient::on_write(
    const boost::system::error_code& ec,
    std::size_t /*bytes_transferred*/)
{
    write_active_ = false;

    if (ec)
    {
        if (!user_disconnect_)
        {
            fail(ConnectionErrorClass::Temporary, "write failed", ec);
        }

        return;
    }

    tx_queue_.pop_front();

    if (!tx_queue_.empty() && state_ == ConnectionState::Connected)
    {
        begin_write();
    }
}

void WssClient::disconnect()
{
    if (state_ == ConnectionState::Disconnected ||
        state_ == ConnectionState::Closing)
    {
        return;
    }

    user_disconnect_ = true;

    if (state_ == ConnectionState::Connected)
    {
        set_state(ConnectionState::Closing);

        // handshake_timeout des WebSocket-Streams begrenzt auch das Close
        ws_.async_close(
            websocket::close_code::normal,
            beast::bind_front_handler(
                &WssClient::on_close, shared_from_this()));

        return;
    }

    // Verbindungsaufbau laeuft noch: alles abbrechen
    set_state(ConnectionState::Closing);

    resolve_timer_.cancel();
    resolver_.cancel();

    close_transport();
    set_state(ConnectionState::Disconnected);
    notify_disconnected_once();
}

void WssClient::on_close(const boost::system::error_code& ec)
{
    if (ec)
    {
        log::debug(
            "WEBSOCKET",
            std::string("close finished with: ") + ec.message());
    }
    else
    {
        log::info("WEBSOCKET", "closed");
    }

    close_transport();
    set_state(ConnectionState::Disconnected);
    notify_disconnected_once();
}

void WssClient::fail(
    ConnectionErrorClass error_class,
    const std::string& what,
    const boost::system::error_code& ec)
{
    const std::string message =
        what + ": " + ec.message() +
        " [" + std::string(to_string(error_class)) + "]";

    log::error("NETWORK", message);

    if (error_handler_)
    {
        error_handler_(error_class, message);
    }

    close_transport();
    set_state(ConnectionState::Disconnected);
    notify_disconnected_once();
}

void WssClient::close_transport()
{
    boost::system::error_code ignored;

    beast::get_lowest_layer(ws_).socket().close(ignored);
}

void WssClient::notify_disconnected_once()
{
    if (disconnect_notified_)
    {
        return;
    }

    disconnect_notified_ = true;

    if (disconnected_handler_)
    {
        disconnected_handler_();
    }
}

void WssClient::set_state(ConnectionState state)
{
    if (state_ == state)
    {
        return;
    }

    log::debug(
        "CONNECTION",
        std::string(to_string(state_)) + " -> " +
            std::string(to_string(state)));

    state_ = state;
}

ConnectionState WssClient::state() const
{
    return state_;
}

void WssClient::set_message_handler(MessageHandler handler)
{
    message_handler_ = std::move(handler);
}

void WssClient::set_connected_handler(ConnectedHandler handler)
{
    connected_handler_ = std::move(handler);
}

void WssClient::set_disconnected_handler(DisconnectedHandler handler)
{
    disconnected_handler_ = std::move(handler);
}

void WssClient::set_error_handler(ErrorHandler handler)
{
    error_handler_ = std::move(handler);
}

} // namespace fountainer::network
