#pragma once

#include <string_view>

namespace fountainer::protocol
{

// Schnittstelle zwischen Transport und (spaeterer) Fountain-Protokollschicht.
// Der Transport (WssClient/ConnectionManager) kennt keine Fountain-
// Nachrichtentypen; die spaetere Fountain-v2.2-Schicht ersetzt lediglich den
// DebugProtocolHandler durch einen FountainProtocolHandler.
class IProtocolHandler
{
public:
    virtual ~IProtocolHandler() = default;

    virtual void on_connected() = 0;

    virtual void on_disconnected() = 0;

    virtual void on_message(std::string_view message) = 0;
};

} // namespace fountainer::protocol
