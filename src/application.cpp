#include <fountainer/application.hpp>

#include <csignal>

#include <fountainer/logging/logger.hpp>

namespace fountainer
{

Application::Application(const std::string& config_file)
    : config_(load_config(config_file))
{
    log::set_level(config_.logging.level);

    log::info("CONFIG", "loaded " + config_file);
}

int Application::run()
{
    log::info("APP", "starting fountainer_client");

    // std::runtime_error von hier (z. B. kaputte Zertifikatsdateien)
    // faengt main()
    tls_.emplace(config_.tls);

    manager_.emplace(io_, *tls_, config_, protocol_);

    protocol_.set_send_function(
        [this](std::string message)
        {
            return manager_->send(std::move(message));
        });

    protocol_.set_greeting("ping from fountainer_client");

    manager_->set_terminate_handler(
        [this](int code)
        {
            exit_code_ = code;

            stop();
        });

    signals_.emplace(io_, SIGINT, SIGTERM);

    signals_->async_wait(
        [this](const boost::system::error_code& ec, int signal_number)
        {
            if (ec)
            {
                return;
            }

            log::info(
                "APP",
                "signal " + std::to_string(signal_number) +
                    " received, shutting down");

            stop();
        });

    manager_->start();

    io_.run();

    log::info("APP", "stopped");

    return exit_code_;
}

void Application::stop()
{
    // Reihenfolge: Reconnect deaktivieren -> Verbindung schliessen ->
    // Signale abmelden; io_context endet, sobald keine Arbeit mehr ansteht.
    if (manager_)
    {
        manager_->stop();
    }

    if (signals_)
    {
        signals_->cancel();
    }
}

} // namespace fountainer
