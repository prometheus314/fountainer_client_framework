#pragma once

#include <string_view>

namespace fountainer::network
{

// Klassifizierung fuer die Reconnect-Entscheidung:
//   Temporary      -> Reconnect mit Backoff
//   Authentication -> langer Backoff (keine Auth-Failure-Strikes beim
//                     Geraet fuellen), kein schnelles Endlos-Reconnect
//   Configuration  -> stoppen
//   Protocol       -> Reconnect mit Backoff (Server evtl. im Neustart)
//   Fatal          -> stoppen
enum class ConnectionErrorClass
{
    Temporary,
    Authentication,
    Configuration,
    Protocol,
    Fatal
};

constexpr std::string_view to_string(ConnectionErrorClass error_class)
{
    switch (error_class)
    {
    case ConnectionErrorClass::Temporary:
        return "temporary";
    case ConnectionErrorClass::Authentication:
        return "authentication";
    case ConnectionErrorClass::Configuration:
        return "configuration";
    case ConnectionErrorClass::Protocol:
        return "protocol";
    case ConnectionErrorClass::Fatal:
        return "fatal";
    }

    return "?";
}

} // namespace fountainer::network
