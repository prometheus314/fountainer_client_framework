#pragma once

#include <optional>
#include <string>

#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>

#include <fountainer/config.hpp>
#include <fountainer/network/connection_manager.hpp>
#include <fountainer/protocol/debug_protocol_handler.hpp>
#include <fountainer/security/tls_context.hpp>

namespace fountainer
{

// Steuert den Lebenszyklus: Konfiguration, Logging, TLS, ConnectionManager,
// Signalhandling, Event Loop, kontrolliertes Shutdown.
class Application
{
public:
    // Laedt und validiert die Konfiguration (wirft ConfigError)
    explicit Application(const std::string& config_file);

    int run();

    void stop();

private:
    Config config_;

    boost::asio::io_context io_;

    std::optional<security::TlsContext> tls_;

    protocol::DebugProtocolHandler protocol_;

    std::optional<network::ConnectionManager> manager_;

    std::optional<boost::asio::signal_set> signals_;

    int exit_code_ = 0;
};

} // namespace fountainer
