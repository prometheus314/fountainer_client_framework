#pragma once

#include <string_view>

namespace fountainer::network
{

enum class ConnectionState
{
    Disconnected,

    Resolving,

    Connecting,

    TlsHandshake,

    WebSocketHandshake,

    Connected,

    Closing,

    ReconnectWait
};

constexpr std::string_view to_string(ConnectionState state)
{
    switch (state)
    {
    case ConnectionState::Disconnected:
        return "DISCONNECTED";
    case ConnectionState::Resolving:
        return "RESOLVING";
    case ConnectionState::Connecting:
        return "CONNECTING";
    case ConnectionState::TlsHandshake:
        return "TLS_HANDSHAKE";
    case ConnectionState::WebSocketHandshake:
        return "WS_HANDSHAKE";
    case ConnectionState::Connected:
        return "CONNECTED";
    case ConnectionState::Closing:
        return "CLOSING";
    case ConnectionState::ReconnectWait:
        return "RECONNECT_WAIT";
    }

    return "?";
}

} // namespace fountainer::network
