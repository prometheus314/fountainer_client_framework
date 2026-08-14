#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>

#include <fountainer/network/connection_error.hpp>
#include <fountainer/network/connection_state.hpp>

namespace fountainer::network
{

// Begrenzte TX-Queue (Policy: neue Nachricht ablehnen, Fehler melden)
inline constexpr std::size_t kMaxTxQueue = 100;

// Der firmware_server erzwingt LOCAL_MAX_FRAME_SIZE = 4096 — groessere
// TX-Frames wuerden vom Geraet abgelehnt.
inline constexpr std::size_t kMaxTxFrameSize = 4096;

// RX darf grosszuegiger bleiben (Geraeteantworten sind <= 4096 B)
inline constexpr std::size_t kMaxRxFrameSize = 64 * 1024;

struct WssClientOptions
{
    std::string subprotocol = "fountain";

    std::chrono::seconds connect_timeout{10};

    // CA-Pinning + Peer-Verify uebernimmt der TlsContext; die zusaetzliche
    // Hostname-Pruefung folgt TlsConfig::verify_hostname:
    // "auto" = nur bei Domain-Endpunkten, "on"/"off" = erzwungen.
    std::string verify_hostname = "auto";
};

// Reiner WSS-Transport. Kennt keine Fountain-Nachrichtentypen und keine
// Fountain-JSON-Strukturen. Eine Instanz traegt genau einen
// Verbindungsversuch bzw. eine Verbindung; fuer einen Reconnect erzeugt der
// ConnectionManager eine frische Instanz (sauberer Beast-Stream-Zustand).
//
// Threading: Alle Methoden und Callbacks laufen auf dem io_context-Thread
// (Single-Thread-Modell der ersten Ausbaustufe).
class WssClient : public std::enable_shared_from_this<WssClient>
{
public:
    using MessageHandler = std::function<void(std::string_view)>;

    using ConnectedHandler = std::function<void()>;

    using DisconnectedHandler = std::function<void()>;

    using ErrorHandler =
        std::function<void(ConnectionErrorClass, const std::string&)>;

    WssClient(
        boost::asio::io_context& io,
        boost::asio::ssl::context& ssl,
        WssClientOptions options);

    void connect(
        std::string host,
        uint16_t port,
        std::string path);

    // Kontrolliertes Schliessen (WebSocket Close, dann TCP)
    void disconnect();

    // false: nicht verbunden, Frame > kMaxTxFrameSize oder Queue voll
    bool send(std::string message);

    void set_message_handler(MessageHandler handler);

    void set_connected_handler(ConnectedHandler handler);

    void set_disconnected_handler(DisconnectedHandler handler);

    void set_error_handler(ErrorHandler handler);

    ConnectionState state() const;

private:
    using WsStream = boost::beast::websocket::stream<
        boost::beast::ssl_stream<boost::beast::tcp_stream>>;

    void set_state(ConnectionState state);

    void on_resolve(
        const boost::system::error_code& ec,
        boost::asio::ip::tcp::resolver::results_type results);

    void on_connect(
        const boost::system::error_code& ec,
        const boost::asio::ip::tcp::endpoint& endpoint);

    void on_tls_handshake(const boost::system::error_code& ec);

    void on_ws_handshake(const boost::system::error_code& ec);

    void do_read();

    void on_read(
        const boost::system::error_code& ec,
        std::size_t bytes_transferred);

    void begin_write();

    void on_write(
        const boost::system::error_code& ec,
        std::size_t bytes_transferred);

    void on_close(const boost::system::error_code& ec);

    // Fehlerpfad: loggen, klassifizieren, Socket schliessen,
    // Disconnected-Uebergang ausloesen
    void fail(
        ConnectionErrorClass error_class,
        const std::string& what,
        const boost::system::error_code& ec);

    void close_transport();

    void notify_disconnected_once();

    boost::asio::ip::tcp::resolver resolver_;

    WsStream ws_;

    boost::asio::steady_timer resolve_timer_;

    boost::beast::flat_buffer rx_buffer_;

    std::deque<std::string> tx_queue_;

    bool write_active_ = false;

    ConnectionState state_ = ConnectionState::Disconnected;

    WssClientOptions options_;

    std::string host_;

    uint16_t port_ = 0;

    std::string path_;

    bool user_disconnect_ = false;

    bool disconnect_notified_ = true;

    MessageHandler message_handler_;

    ConnectedHandler connected_handler_;

    DisconnectedHandler disconnected_handler_;

    ErrorHandler error_handler_;
};

} // namespace fountainer::network
