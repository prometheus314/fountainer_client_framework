#include <fountainer/protocol/debug_protocol_handler.hpp>

#include <fountainer/logging/logger.hpp>

namespace fountainer::protocol
{

namespace
{

constexpr std::size_t kLogPreviewLimit = 512;

} // namespace

void DebugProtocolHandler::set_send_function(SendFunction send)
{
    send_ = std::move(send);
}

void DebugProtocolHandler::set_greeting(std::string greeting)
{
    greeting_ = std::move(greeting);
}

void DebugProtocolHandler::on_connected()
{
    log::info("PROTOCOL", "connected");

    if (!greeting_.empty() && send_)
    {
        if (send_(greeting_))
        {
            log::info("PROTOCOL", "greeting sent: " + greeting_);
        }
        else
        {
            log::warn("PROTOCOL", "greeting could not be sent");
        }
    }
}

void DebugProtocolHandler::on_disconnected()
{
    log::info("PROTOCOL", "disconnected");
}

void DebugProtocolHandler::on_message(std::string_view message)
{
    std::string preview(message.substr(0, kLogPreviewLimit));

    if (message.size() > kLogPreviewLimit)
    {
        preview += "... (" + std::to_string(message.size()) + " bytes)";
    }

    log::info("PROTOCOL", "message received: " + preview);
}

} // namespace fountainer::protocol
