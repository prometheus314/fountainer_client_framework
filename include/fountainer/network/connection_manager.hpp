#pragma once

#include <functional>
#include <memory>
#include <string>

#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>

#include <fountainer/config.hpp>
#include <fountainer/network/backoff.hpp>
#include <fountainer/network/connection_error.hpp>
#include <fountainer/network/connection_state.hpp>
#include <fountainer/network/wss_client.hpp>
#include <fountainer/protocol/protocol_handler.hpp>
#include <fountainer/security/tls_context.hpp>

namespace fountainer::network
{

// Entscheidet, wann verbunden, reconnectet oder endgueltig gestoppt wird.
// Der eigentliche Transport liegt im WssClient; pro Verbindungsversuch wird
// eine frische WssClient-Instanz erzeugt.
class ConnectionManager
{
public:
    // Ende-Codes fuer den TerminateHandler
    // 0 = regulaeres Ende (auto_reconnect aus), 1 = permanenter Fehler
    using TerminateHandler = std::function<void(int)>;

    ConnectionManager(
        boost::asio::io_context& io,
        security::TlsContext& tls,
        const Config& config,
        protocol::IProtocolHandler& protocol);

    void start();

    void stop();

    ConnectionState state() const;

    // Fuer die (spaetere) Protokollschicht; false wenn nicht verbunden,
    // Frame zu gross oder TX-Queue voll
    bool send(std::string message);

    // Wird gerufen, wenn der Manager endgueltig aufgibt
    // (Configuration/Fatal-Fehler oder auto_reconnect aus)
    void set_terminate_handler(TerminateHandler handler);

private:
    void begin_connect();

    void schedule_reconnect(std::chrono::seconds delay);

    void handle_connected();

    void handle_disconnected();

    void handle_error(
        ConnectionErrorClass error_class,
        const std::string& error);

    boost::asio::io_context& io_;

    security::TlsContext& tls_;

    const Config& config_;

    protocol::IProtocolHandler& protocol_;

    std::shared_ptr<WssClient> client_;

    boost::asio::steady_timer reconnect_timer_;

    ReconnectBackoff backoff_;

    ConnectionErrorClass last_error_ = ConnectionErrorClass::Temporary;

    bool stopping_ = false;

    bool waiting_for_reconnect_ = false;

    // Session hat Connected erreicht (Pairing von on_connected/on_disconnected)
    bool session_connected_ = false;

    TerminateHandler terminate_handler_;
};

} // namespace fountainer::network
