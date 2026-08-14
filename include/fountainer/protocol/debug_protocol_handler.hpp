#pragma once

#include <functional>
#include <string>

#include <fountainer/protocol/protocol_handler.hpp>

namespace fountainer::protocol
{

// Platzhalter fuer die spaetere Fountain-Schicht: loggt Verbindungsereignisse
// und eingehende Textframes. Optional sendet er beim Verbindungsaufbau eine
// Testnachricht (macht den TX-Pfad im Testbed sichtbar).
class DebugProtocolHandler final : public IProtocolHandler
{
public:
    using SendFunction = std::function<bool(std::string)>;

    void set_send_function(SendFunction send);

    // Nachricht, die bei on_connected gesendet wird (leer = nichts senden)
    void set_greeting(std::string greeting);

    void on_connected() override;

    void on_disconnected() override;

    void on_message(std::string_view message) override;

private:
    SendFunction send_;

    std::string greeting_;
};

} // namespace fountainer::protocol
