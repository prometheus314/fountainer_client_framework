// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementierung der Client-Fassade: IO-Thread, Verbindungsaufbau,
// Reconnect-Backoff, Service-Verdrahtung, Builder.
#include "fountainer/client.hpp"

#include <atomic>
#include <condition_variable>
#include <future>
#include <mutex>
#include <random>
#include <thread>
#include <utility>
#include <vector>

#include "fountainer/detail/sync_wait.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>

#include "fountainer/logging/logger.hpp"
#include "fountainer/protocol/fountain_messages.hpp"
#include "fountainer/protocol/session.hpp"
#include "fountainer/transport/wss_transport.hpp"

namespace fountainer {

namespace asio = boost::asio;

namespace {

// Logger-Kategorie fuer alle Meldungen dieser Datei.
constexpr const char* kLogCat = "CLIENT";

// Treibt Session-Deadlines und Poller; 100 ms ist fein genug fuer 250-ms-
// Realtime-Polling und grob genug, um im Leerlauf nicht aufzufallen.
constexpr std::chrono::milliseconds kTickInterval{100};

}  // namespace

// ---------------------------------------------------------------------------
// RawProtocol
// ---------------------------------------------------------------------------

// Uebernimmt die drei Bruecken zum IO-Thread, die Impl::wire_services()
// baut. Vorher ist das Objekt ungebunden (leere std::function).
void RawProtocol::bind(SubmitFn submit, SendFn send, BlockingRunner runner)
{
    submit_ = std::move(submit);
    send_ = std::move(send);
    runner_ = std::move(runner);
}

// Reicht die Nachricht an die Send-Bruecke weiter; diese postet auf den
// IO-Thread und verwirft die Nachricht still, wenn keine Session besteht.
// Ungebunden oder mit unbekanntem Typ wird nur gewarnt und verworfen.
void RawProtocol::send(std::string type, nlohmann::json body)
{
    // Ungebunden oder unbekannter Typ: verwerfen. Ein unbekannter Typ liesse
    // sonst build_message() auf dem IO-Thread werfen (std::terminate).
    if (!send_) {
        log::warn(kLogCat, "raw send dropped: not bound to a client");
        return;
    }
    if (protocol::find_meta(type) == nullptr) {
        log::warn(kLogCat, "raw send dropped: unknown message type '" + type + "'");
        return;
    }
    send_(std::move(type), std::move(body));
}

// Reine Weiterleitung an die Submit-Bruecke (postet auf den IO-Thread und
// uebergibt dort an den Dispatcher der Session).
void RawProtocol::async_request(protocol::RequestSpec spec,
                                protocol::ResponseHandler handler)
{
    // Ohne bind() gibt es keine Session: Fehler ueber den Handler statt
    // std::bad_function_call.
    if (!submit_) {
        if (handler) {
            handler(fail(make_error(ErrorDomain::Internal, ErrorCode::InvalidState,
                                    "raw protocol is not bound to a client")));
        }
        return;
    }
    submit_(std::move(spec), std::move(handler));
}

// Blockierende Variante ueber detail::sync_wait: der Runner startet den
// Request auf dem IO-Thread, der Aufrufer wartet auf die Completion. Ohne
// bind() oder vom IO-Thread aus liefert sync_wait/der Runner einen Fehler.
Result<nlohmann::json> RawProtocol::request(protocol::RequestSpec spec)
{
    return detail::sync_wait<nlohmann::json>(
        runner_,
        [this, spec = std::move(spec)](
            std::function<void(Result<nlohmann::json>)> done) mutable {
            submit_(std::move(spec), std::move(done));
        });
}

// ---------------------------------------------------------------------------
// Client::Impl
// ---------------------------------------------------------------------------

// Gesamter Zustand des Clients hinter dem Pimpl. Besitzt den io_context und
// den einen IO-Thread; Transport, Session, Timer und die Completion-Listen
// werden ausschliesslich dort angefasst. Von fremden Threads lesbar sind nur
// state (atomar) und info (unter info_mutex). Die Lambdas halten this roh —
// Impl liegt auf dem Heap und bleibt beim Move des Clients an seiner Adresse.
struct Client::Impl {
    Endpoint endpoint;
    ClientOptions options{};
    SecurityConfiguration security{};
    std::shared_ptr<protocol::OtaPolicy> ota_policy;

    asio::io_context io;
    asio::executor_work_guard<asio::io_context::executor_type> work_guard;
    std::thread io_thread;
    std::thread::id io_thread_id;

    transport::DialerFactory transport_factory;           // leer = WssTransport
    transport::TransportPtr transport;                    // offene Verbindung
    std::shared_ptr<transport::ITransportDialer> dialer;  // laufender Versuch
    std::unique_ptr<protocol::ControllerSession> session;
    asio::steady_timer tick_timer;
    asio::steady_timer reconnect_timer;

    std::atomic<ClientState> state{ClientState::Disconnected};
    mutable std::mutex info_mutex;
    std::optional<ConnectionInfo> info;

    std::vector<ConnectCompletion> connect_completions;    // nur IO-Thread
    std::vector<std::function<void()>> disconnect_waiters;  // nur IO-Thread
    std::chrono::seconds current_backoff{0};
    bool user_disconnect = false;
    bool was_ready = false;               // Reconnect nur nach erstem Ready
    std::optional<Error> session_failure; // letzte Handshake-/Auth-Ursache
    std::mt19937 rng{std::random_device{}()};

    DatapointManager datapoints;
    DatapointPoller poller;
    CommandService commands;
    LogService logs;
    MaintenanceService maintenance;
    EventBus events;
    RawProtocol raw;

    // Startet den IO-Thread sofort (der work_guard haelt io.run() auch ohne
    // Arbeit am Laufen) und wartet per Promise auf dessen Thread-ID, damit
    // die "bin ich der IO-Thread?"-Pruefungen ab dem ersten Aufruf stimmen.
    explicit Impl(Endpoint ep)
        : endpoint(std::move(ep)),
          work_guard(asio::make_work_guard(io)),
          tick_timer(io),
          reconnect_timer(io),
          poller(datapoints)
    {
        std::promise<std::thread::id> thread_id;
        io_thread = std::thread([this, &thread_id] {
            thread_id.set_value(std::this_thread::get_id());
            io.run();
        });
        io_thread_id = thread_id.get_future().get();
        wire_services();
    }

    // Erst sauber trennen (blockiert, bis die Verbindung zu ist), dann den
    // io_context freigeben und den Thread joinen. Darf nicht auf dem
    // IO-Thread laufen: shutdown() wartet auf Arbeit, die dort ausgefuehrt
    // werden muss.
    ~Impl()
    {
        shutdown();
        work_guard.reset();
        io.stop();
        if (io_thread.joinable()) io_thread.join();
    }

    // ------------------------------------------------------------------
    // Service-Verdrahtung
    // ------------------------------------------------------------------

    // Baut die drei Bruecken (submit, runner, send), ueber die die Services
    // von beliebigen Threads auf den IO-Thread wechseln, und bindet sie an
    // alle Domaenen-Services. Laeuft einmalig im Konstruktor.
    void wire_services()
    {
        // Request auf den IO-Thread posten und dort dem Dispatcher der
        // aktuellen Session uebergeben; ohne Session sofort NotConnected.
        // Der Handler laeuft damit immer auf dem IO-Thread.
        auto submit = [this](protocol::RequestSpec spec,
                             protocol::ResponseHandler handler) {
            asio::post(io, [this, spec = std::move(spec),
                            handler = std::move(handler)]() mutable {
                if (!session) {
                    handler(fail(make_error(ErrorDomain::Disconnected,
                                            ErrorCode::NotConnected,
                                            "client is not connected")));
                    return;
                }
                session->request(std::move(spec), std::move(handler));
            });
        };

        // BlockingRunner fuer die synchronen APIs: postet die Arbeit auf den
        // IO-Thread. Vom IO-Thread selbst wird abgelehnt, weil der Aufrufer
        // danach auf eine Completion warten wuerde, die nur dieser Thread
        // liefern kann.
        auto runner = [this](std::function<void()> work) -> Status {
            if (std::this_thread::get_id() == io_thread_id) {
                return fail(make_error(
                    ErrorDomain::Internal, ErrorCode::InvalidState,
                    "blocking API called from the client IO thread — use the "
                    "async_* variants inside callbacks"));
            }
            asio::post(io, std::move(work));
            return ok();
        };

        // Fire-and-forget: Nachricht auf dem IO-Thread ueber die Session
        // senden; ohne Session wird sie ohne Rueckmeldung verworfen.
        auto send = [this](std::string type, nlohmann::json body) {
            asio::post(io, [this, type = std::move(type), body = std::move(body)] {
                if (session) session->send_message(type, body);
            });
        };

        // Maintenance bekommt keinen eigenen Kanal, sondern die anderen
        // Services plus eine Abfrage, die enable_test_commands bei jedem
        // Aufruf frisch aus den Optionen liest.
        datapoints.bind(submit, runner);
        commands.bind(submit, runner);
        logs.bind(submit, runner, datapoints);
        maintenance.bind(datapoints, commands,
                         [this] { return options.enable_test_commands; });
        raw.bind(submit, std::move(send), runner);
    }

    // ------------------------------------------------------------------
    // Zustand
    // ------------------------------------------------------------------

    // IO-Thread. Setzt den atomaren Zustand und veroeffentlicht bei einem
    // echten Wechsel ein ConnectionStateChange auf dem EventBus (synchron,
    // die Handler laufen also auf dem IO-Thread). Gleicher Zustand = No-op.
    // ready_info nur beim Wechsel nach Ready, cause bei Verlust/Fehler.
    void enter_state(ClientState next, std::optional<ConnectionInfo> ready_info,
                     std::optional<Error> cause)
    {
        const ClientState previous = state.exchange(next);
        if (previous == next) return;
        log::debug(kLogCat, std::string(to_string(previous)) + " -> " +
                                std::string(to_string(next)));
        ConnectionStateChange change;
        change.previous = previous;
        change.current = next;
        change.info = std::move(ready_info);
        change.cause = std::move(cause);
        events.publish(change);
    }

    // ------------------------------------------------------------------
    // Verbindungsaufbau (IO-Thread)
    // ------------------------------------------------------------------

    // IO-Thread. Startet eine Verbindungsrunde oder haengt die Completion an
    // die bereits laufende; completion darf leer sein (automatischer
    // Reconnect). Jede Completion wird genau einmal bedient: sofort (Ready,
    // Konfigurationsfehler) oder ueber complete_connect().
    void begin_connect(ConnectCompletion completion)
    {
        const ClientState current = state.load();

        // Bereits verbunden ⇒ sofort antworten statt die Completion
        // stillschweigend einzureihen (haette nie gefeuert -> Deadlock).
        if (current == ClientState::Ready) {
            // Laeuft gerade ein disconnect(), ist "verbunden" nur noch ein
            // Uebergangszustand: nicht als Erfolg melden.
            if (user_disconnect) {
                if (completion) {
                    completion(fail(make_error(ErrorDomain::Internal,
                                               ErrorCode::InvalidState,
                                               "disconnect in progress")));
                }
                return;
            }
            if (completion) completion(Result<ConnectionInfo>(*info_copy()));
            return;
        }
        if (completion) connect_completions.push_back(std::move(completion));
        if (current != ClientState::Disconnected &&
            current != ClientState::Reconnecting) {
            return;   // Versuch laeuft; Completion haengt an derselben Runde
        }
        // Manueller connect() waehrend des Backoffs ersetzt den Timer.
        reconnect_timer.cancel();

        // Konfiguration pruefen (TLS nur ohne eigene Transport-Factory
        // Pflicht) und fuer die Dauer der Verbindung sperren.
        // Ein Fehler laeuft ueber handle_connection_lost(): Sperre loesen,
        // Zustand setzen und - falls die Runde vom Reconnect-Timer kam -
        // den naechsten Versuch planen statt in Reconnecting zu haengen.
        // Neue Runde: ein frueheres disconnect() gilt nicht mehr, sonst
        // wuerde ein Konfigurationsfehler als "cancelled" gemeldet.
        user_disconnect = false;
        if (auto status = security.validate(!transport_factory); !status) {
            handle_connection_lost(status.error());
            return;
        }
        security.lock();
        session_failure.reset();
        // Pro Verbindungsrunde eine frische Session — die Konfiguration
        // (Credentials, KID, OTA-Policy) kann sich zwischen Verbindungen
        // geaendert haben.
        session.reset();

        // Dialer bauen (SSL-Kontext laden bzw. Factory fragen); scheitert
        // das, endet die Runde wie ein Verbindungsverlust - sonst bliebe
        // die Sicherheitskonfiguration gesperrt, obwohl nichts verbunden ist.
        auto opened_dialer = make_dialer();
        if (!opened_dialer) {
            handle_connection_lost(opened_dialer.error());
            return;
        }

        ensure_session();
        enter_state(ClientState::Resolving, std::nullopt, std::nullopt);
        dialer = std::move(*opened_dialer);

        // Der Transport meldet keine Zwischenphasen: der Zustand bleibt
        // Resolving, bis der WebSocket offen ist. attempt haelt den Dialer
        // am Leben, auch nachdem dialer in der Completion geleert wurde.
        // Weiter geht es in on_dial_finished().
        dialer->async_open([this, attempt = dialer](
                               Result<transport::TransportPtr> opened) {
            on_dial_finished(std::move(opened));
        });
    }

    // IO-Thread. Kopie der zuletzt gemeldeten ConnectionInfo unter dem
    // Mutex (nullopt vor dem ersten Ready).
    std::optional<ConnectionInfo> info_copy() const
    {
        std::lock_guard lock(info_mutex);
        return info;
    }

    // IO-Thread, Completion des Dialers. Fehler -> Runde endet wie ein
    // Verbindungsverlust. Erfolg -> Transport uebernehmen, Empfangs- und
    // Close-Handler verdrahten, Fountain-Handshake anstossen, Tick starten.
    void on_dial_finished(Result<transport::TransportPtr> opened)
    {
        dialer.reset();
        if (!opened) {
            handle_connection_lost(opened.error());
            return;
        }
        transport = std::move(*opened);
        // Eingehende Text-Frames gehen unveraendert an die Session.
        transport->set_receive_handler(
            [this](std::string_view frame) { session->on_text(frame); });
        // Schliessen des Transports (egal von welcher Seite) raeumt auf.
        transport->set_close_handler(
            [this](Error error) { handle_transport_closed(std::move(error)); });

        enter_state(ClientState::FountainHandshaking, std::nullopt, std::nullopt);
        session->on_transport_open();
        arm_tick();
    }

    // Ohne Factory den WSS-Transport bauen; mit Factory kommt der Dialer von
    // aussen und erhaelt eine post()-Funktion fuer den IO-Thread.
    Result<std::shared_ptr<transport::ITransportDialer>> make_dialer()
    {
        if (transport_factory) {
            auto custom = transport_factory(
                [this](std::function<void()> work) { asio::post(io, std::move(work)); });
            if (!custom) {
                return fail(internal_error("transport factory returned no dialer"));
            }
            return custom;
        }
        auto ssl = transport::make_ssl_context(*security.tls());
        if (!ssl) return fail(ssl.error());

        transport::WssOptions wss_options;
        wss_options.connect_timeout = options.connect_timeout;
        wss_options.idle_timeout = options.transport_idle_timeout;
        return std::static_pointer_cast<transport::ITransportDialer>(
            transport::WssTransport::create(io.get_executor(), *ssl, endpoint,
                                            security.tls()->identity_policy(),
                                            wss_options));
    }

    // IO-Thread. Legt die ControllerSession an, falls keine existiert:
    // Konfiguration aus security/options kopieren, Sende- und Close-Funktion
    // auf den jeweils aktuellen Transport legen, Session-Callbacks auf
    // Zustand, Datenpunktmanager und EventBus verdrahten.
    void ensure_session()
    {
        if (session) return;

        // Ohne set_hmac() (nur eigener CredentialProvider) ist kid() leer;
        // dann gilt "1" als Vorgabe.
        protocol::ControllerSessionConfig config;
        config.credentials = security.credentials();
        config.kid = security.kid().empty() ? "1" : security.kid();
        config.expected_device_id = security.expected_device_id();
        config.ota_policy = ota_policy;
        config.handshake_timeout = options.handshake_timeout;
        config.default_request_timeout = options.default_request_timeout;
        config.budget = options.rate_budget;

        session = std::make_unique<protocol::ControllerSession>(
            std::move(config),
            // Sendefunktion der Session: false = kein offener Transport.
            // Ein spaeterer Sendefehler wird nur geloggt; der Request
            // laeuft dann in seinen Timeout bzw. den Verbindungsabbruch.
            [this](std::string frame) {
                if (!transport || !transport->is_open()) return false;
                transport->async_send(std::move(frame), [](Status sent) {
                    if (!sent) {
                        log::debug(kLogCat, "send failed: " + sent.error().to_string());
                    }
                });
                return true;
            },
            // Close-Funktion der Session (z. B. Protokoll-/Auth-Fehler).
            [this](std::uint16_t code, std::string reason) {
                if (transport) transport->close(code, std::move(reason));
            });

        protocol::ControllerSession::Callbacks callbacks;
        // Handshake fertig: ConnectionInfo unter dem Mutex ablegen, Backoff
        // zuruecksetzen, Reconnect freischalten (was_ready), Poller neu
        // anlaufen lassen. Zustand ZUERST, dann die connect()-Completions.
        callbacks.on_ready = [this](const ConnectionInfo& ready) {
            {
                std::lock_guard lock(info_mutex);
                info = ready;
            }
            was_ready = true;
            current_backoff = std::chrono::seconds{0};
            enter_state(ClientState::Ready, ready, std::nullopt);
            poller.on_reconnected();
            complete_connect(Result<ConnectionInfo>(ready));
        };
        // Ursache nur merken; gemeldet wird sie in handle_transport_closed(),
        // sobald der Transport nach dem Fehler tatsaechlich zu ist.
        callbacks.on_failed = [this](Error error) { session_failure = error; };
        // Unaufgeforderte Reports fliessen in den Datenpunkt-Cache, alle
        // uebrigen Geraetenachrichten unveraendert auf den EventBus.
        callbacks.on_dp_report = [this](const nlohmann::json& dp,
                                        std::optional<std::uint32_t> seq) {
            datapoints.ingest_report(dp, DatapointSource::UnsolicitedReport, seq);
        };
        callbacks.on_heartbeat = [this](const Heartbeat& hb) { events.publish(hb); };
        callbacks.on_device_alert = [this](const DeviceAlert& alert) {
            events.publish(alert);
        };
        callbacks.on_ota_status = [this](const OtaStatus& status) {
            events.publish(status);
        };
        callbacks.on_error_report = [this](const ErrorReport& report) {
            events.publish(report);
        };
        callbacks.on_warning = [this](const ProtocolWarning& warning) {
            events.publish(warning);
        };
        callbacks.on_unknown = [this](std::string_view type,
                                      const nlohmann::json& message) {
            events.publish_unknown(type, message);
        };
        session->set_callbacks(std::move(callbacks));
    }

    // IO-Thread. Selbst nachladender 100-ms-Timer: treibt die Deadlines der
    // Session und — nur im Zustand Ready — den Poller. Die Kette endet, wenn
    // der Timer abgebrochen wird oder kein offener Transport mehr da ist;
    // die naechste Verbindungsrunde startet sie neu.
    void arm_tick()
    {
        tick_timer.expires_after(kTickInterval);
        tick_timer.async_wait([this](const boost::system::error_code& ec) {
            if (ec || !transport || !transport->is_open()) return;
            const auto now = protocol::Clock::now();
            session->tick(now);
            if (state.load() == ClientState::Ready) {
                poller.tick(now, session->last_tx());
            }
            arm_tick();
        });
    }

    // ------------------------------------------------------------------
    // Verbindungsverlust / Reconnect (IO-Thread)
    // ------------------------------------------------------------------

    // IO-Thread, CloseHandler des Transports (genau einmal pro offener
    // Verbindung). Gibt den Transport frei, laesst die Session ihre offenen
    // Requests abbrechen, markiert alle Cache-Werte als veraltet und
    // entscheidet danach ueber Reconnect oder Ende.
    void handle_transport_closed(Error error)
    {
        tick_timer.cancel();
        transport.reset();

        // Die Session kennt die praezisere Ursache (auth_failed, ...).
        const Error cause = session_failure ? *session_failure : error;
        if (session) session->on_transport_closed(cause);
        datapoints.mark_all_stale();

        handle_connection_lost(cause);
    }

    // IO-Thread. Gemeinsamer Endpunkt fuer "Aufbau gescheitert" und
    // "Verbindung verloren". Drei Ausgaenge: gewolltes Trennen ->
    // Disconnected, Fehler ohne Reconnect -> Disconnected mit Ursache,
    // sonst -> Reconnecting mit Backoff-Timer. Wartende connect()-
    // Completions bekommen in jedem Fall einen Fehler.
    void handle_connection_lost(Error cause)
    {
        // Vom Nutzer ausgeloest: kein Fehler als Ursache, wartende
        // connect()-Aufrufe enden mit Cancelled, disconnect()-Warter frei.
        if (user_disconnect) {
            security.unlock();
            enter_state(ClientState::Disconnected, std::nullopt, std::nullopt);
            complete_connect(fail(cancelled_error("connect")));
            complete_disconnect();
            return;
        }

        // Ein laufender connect()-Aufruf bekommt den Fehler direkt; der
        // automatische Reconnect greift erst NACH einem erfolgreichen
        // connect() — Erstverbindungsfehler sollen sichtbar scheitern.
        // Reihenfolge: ERST den Zustand setzen, DANN die Completions rufen —
        // sonst sieht der Aufrufer nach connect() noch einen Zwischenzustand.
        if (!was_ready || !options.reconnect.enabled) {
            security.unlock();
            enter_state(ClientState::Disconnected, std::nullopt, cause);
            complete_connect(fail(std::move(cause)));
            return;
        }

        const std::chrono::seconds delay = next_reconnect_delay(
            cause.domain == ErrorDomain::Authentication);

        log::info(kLogCat, "reconnect in " + std::to_string(delay.count()) +
                               " s (" + cause.to_string() + ")");
        enter_state(ClientState::Reconnecting, std::nullopt, cause);
        complete_connect(fail(std::move(cause)));

        // Naechsten Versuch ohne Completion starten; ein Abbruch des Timers
        // (disconnect oder manueller connect()) beendet die Kette.
        reconnect_timer.expires_after(delay);
        reconnect_timer.async_wait([this](const boost::system::error_code& ec) {
            if (ec || user_disconnect) return;
            begin_connect(nullptr);
        });
    }

    // IO-Thread. Wartezeit bis zum naechsten Reconnect-Versuch. Auth-Fehler
    // bekommen den festen Abstand (nicht die Auth-Failure-Strikes des
    // Geraets fuellen) und veraendern den Backoff nicht; sonst wird der
    // Backoff fortgeschrieben und optional bis zu 25 % Jitter addiert.
    std::chrono::seconds next_reconnect_delay(bool auth_failure)
    {
        std::chrono::seconds delay =
            options.reconnect.next_delay(current_backoff, auth_failure);
        if (auth_failure) return delay;

        current_backoff = delay;
        if (options.reconnect.jitter && delay.count() > 1) {
            std::uniform_int_distribution<long> dist(0, delay.count() / 4);
            delay += std::chrono::seconds(dist(rng));
        }
        return delay;
    }

    // IO-Thread. Bedient alle wartenden connect()-Completions mit demselben
    // Ergebnis. Die Liste wird vorher herausgetauscht, damit eine Completion
    // gefahrlos erneut connect() anstossen kann.
    void complete_connect(Result<ConnectionInfo> result)
    {
        auto completions = std::exchange(connect_completions, {});
        for (auto& completion : completions) completion(result);
    }

    // IO-Thread. Weckt alle disconnect()-Warter, sobald die Verbindung
    // wirklich zu ist; Liste aus demselben Grund vorher herausgetauscht.
    void complete_disconnect()
    {
        auto waiters = std::exchange(disconnect_waiters, {});
        for (auto& waiter : waiters) waiter();
    }

    // ------------------------------------------------------------------
    // Shutdown
    // ------------------------------------------------------------------

    // IO-Thread. done wird gerufen, sobald die Verbindung WIRKLICH zu ist
    // (nicht nur der Close angestossen wurde) — Grundlage fuer disconnect()
    // und async_disconnect().
    void request_disconnect(std::function<void()> done)
    {
        user_disconnect = true;
        // Neue Sitzung nach disconnect(): der naechste connect() ist wieder
        // eine Erstverbindung (Fehler melden statt still wiederholen).
        was_ready = false;
        current_backoff = std::chrono::seconds{0};
        poller.stop();
        reconnect_timer.cancel();
        tick_timer.cancel();

        // Weder Transport noch Versuch (getrennt oder im Backoff): sofort
        // fertig.
        if (!transport && !dialer) {
            security.unlock();
            enter_state(ClientState::Disconnected, std::nullopt, std::nullopt);
            if (done) done();
            return;
        }

        // In beiden uebrigen Faellen kommt done spaeter ueber
        // handle_connection_lost (user_disconnect) -> complete_disconnect.
        if (done) disconnect_waiters.push_back(std::move(done));
        if (transport) {
            // Offene Verbindung: Close anstossen, der CloseHandler meldet.
            transport->close(transport::kCloseNormal, "client shutdown");
        } else {
            // Verbindungsaufbau laeuft noch: abbrechen; die Open-Completion
            // kommt dann mit einem Fehler.
            dialer->cancel();
        }
    }

    // IO-Thread. Dispatcher-Zaehler der aktuellen Session; ohne Session
    // alles 0.
    protocol::DispatcherMetrics current_metrics() const
    {
        return session ? session->metrics() : protocol::DispatcherMetrics{};
    }

    // Fremd-Thread (nie IO-Thread — der Aufrufer blockiert, bis dieser die
    // gepostete Arbeit erledigt hat). Stoesst request_disconnect() an und
    // wartet, bis die Verbindung zu ist. Der Promise liegt auf dem Stack;
    // das ist sicher, weil erst nach set_value() zurueckgekehrt wird.
    void shutdown()
    {
        std::promise<void> done;
        asio::post(io, [this, &done] {
            request_disconnect([&done] { done.set_value(); });
        });
        done.get_future().wait();
    }
};

// ---------------------------------------------------------------------------
// Client
// ---------------------------------------------------------------------------

// Legt Impl an und startet damit bereits den IO-Thread; eine Verbindung
// wird erst mit connect() aufgebaut.
Client::Client(Endpoint endpoint) : impl_(std::make_unique<Impl>(std::move(endpoint)))
{
}

// Destruktor und Moves stehen hier, weil Impl erst in dieser Datei
// vollstaendig ist. Das Zerstoeren trennt die Verbindung und joint den
// IO-Thread (siehe ~Impl); ein weggemovter Client hat kein Impl mehr und
// darf nur noch zerstoert oder neu zugewiesen werden.
Client::~Client() = default;
// Move-Konstruktor: uebernimmt Impl (und damit IO-Thread und Services).
Client::Client(Client&&) noexcept = default;
// Move-Zuweisung: zerstoert das bisherige Impl (trennt, joint) und
// uebernimmt das der Quelle.
Client& Client::operator=(Client&&) noexcept = default;

// Einstieg in die Fluent-Konfiguration; der Client entsteht erst in build().
Client::Builder Client::builder(Endpoint endpoint)
{
    return Builder{std::move(endpoint)};
}

// Direkte Referenzen auf die Konfiguration in Impl, ohne Lock: gelesen
// werden sie auf dem IO-Thread beim Verbindungsaufbau (begin_connect,
// make_dialer, ensure_session) bzw. beim Reconnect-Backoff.
SecurityConfiguration& Client::security() noexcept { return impl_->security; }
// Laufzeitoptionen in Impl; gleiche Regeln wie bei security().
ClientOptions& Client::options() noexcept { return impl_->options; }

// Wird nur gespeichert (ohne Lock); wirksam ab der naechsten
// Verbindungsrunde, weil ensure_session() die Policy in die Session kopiert.
void Client::set_ota_policy(std::shared_ptr<protocol::OtaPolicy> policy)
{
    impl_->ota_policy = std::move(policy);
}

// Wird nur gespeichert (ohne Lock); make_dialer() fragt die Factory pro
// Verbindungsrunde nach einem frischen Dialer.
void Client::set_transport_factory(transport::DialerFactory factory)
{
    impl_->transport_factory = std::move(factory);
}

// Von jedem Thread aufrufbar: postet begin_connect() auf den IO-Thread.
// Der rohe Impl-Zeiger ist gueltig, weil ~Impl den IO-Thread joint, bevor
// Impl freigegeben wird.
void Client::async_connect(ConnectCompletion completion)
{
    asio::post(impl_->io, [impl = impl_.get(), completion = std::move(completion)] {
        impl->begin_connect(std::move(completion));
    });
}

// Synchroner Wrapper um async_connect(): wartet auf die Completion (Ready
// oder Fehler). Vom IO-Thread verboten, weil der Aufruf sich selbst blockierte.
Result<ConnectionInfo> Client::connect()
{
    if (std::this_thread::get_id() == impl_->io_thread_id) {
        return fail(make_error(ErrorDomain::Internal, ErrorCode::InvalidState,
                               "connect() must not be called from the IO thread"));
    }

    // Uebergabepunkt zwischen IO-Thread (schreibt result) und Aufrufer
    // (wartet auf cv). Per shared_ptr geteilt, damit die Completion auch
    // dann noch ein gueltiges Ziel hat, wenn der Aufrufer schon zurueck ist.
    struct Shared {
        std::mutex mutex;
        std::condition_variable cv;
        std::optional<Result<ConnectionInfo>> result;
    };
    auto shared = std::make_shared<Shared>();

    async_connect([shared](Result<ConnectionInfo> value) {
        std::lock_guard lock(shared->mutex);
        shared->result = std::move(value);
        shared->cv.notify_all();
    });

    std::unique_lock lock(shared->mutex);
    shared->cv.wait(lock, [&] { return shared->result.has_value(); });
    return std::move(*shared->result);
}

// Blockiert ueber Impl::shutdown(), bis die Verbindung zu ist. Vom IO-Thread
// verboten (wuerde auf sich selbst warten). Liefert sonst immer ok(), auch
// wenn gar keine Verbindung bestand.
Result<void> Client::disconnect()
{
    if (std::this_thread::get_id() == impl_->io_thread_id) {
        return fail(make_error(ErrorDomain::Internal, ErrorCode::InvalidState,
                               "disconnect() must not be called from the IO thread"));
    }
    impl_->shutdown();
    return ok();
}

// Postet request_disconnect() auf den IO-Thread. Die VoidCompletion wird in
// ein parameterloses done verpackt und kommt auf dem IO-Thread mit ok();
// eine leere Completion bleibt leer, damit kein Warter eingereiht wird.
void Client::async_disconnect(VoidCompletion completion)
{
    asio::post(impl_->io, [impl = impl_.get(), completion = std::move(completion)] {
        impl->request_disconnect(
            completion ? std::function<void()>([completion] { completion(ok()); })
                       : std::function<void()>{});
    });
}

// Atomarer Lesezugriff auf den Verbindungszustand, von jedem Thread.
ClientState Client::state() const noexcept { return impl_->state.load(); }
// Kurzform fuer state() == ClientState::Ready.
bool Client::ready() const noexcept { return state() == ClientState::Ready; }

// Kopie unter info_mutex. Der Wert wird beim Ready gesetzt und beim Trennen
// nicht geloescht — er beschreibt also die letzte erfolgreiche Verbindung.
std::optional<ConnectionInfo> Client::connection_info() const
{
    return impl_->info_copy();
}

// Zugriff auf die Services in Impl. Die Referenzen bleiben gueltig, solange
// der Client lebt (auch ueber Reconnects und einen Move des Clients hinweg).

// Datenpunkte lesen/schreiben/abonnieren, inklusive Cache.
DatapointManager& Client::datapoints() noexcept { return impl_->datapoints; }
// Zyklisches Abfragen von Datenpunkten und Keepalive.
DatapointPoller& Client::polling() noexcept { return impl_->poller; }
// Geraetekommandos (Pumpensteuerung usw.).
CommandService& Client::commands() noexcept { return impl_->commands; }
// Abruf der Geraetelogs.
LogService& Client::logs() noexcept { return impl_->logs; }
// Wartungs- und Diagnoseoperationen.
MaintenanceService& Client::maintenance() noexcept { return impl_->maintenance; }
// Spontane Geraeteereignisse und Zustandswechsel.
EventBus& Client::events() noexcept { return impl_->events; }
// Rohe Protokoll-Requests fuer Werkzeuge/Tests.
RawProtocol& Client::raw() noexcept { return impl_->raw; }

// ---------------------------------------------------------------------------
// Client::Builder
// ---------------------------------------------------------------------------

// Die with_*-Methoden merken sich nur den Wert; angewendet und geprueft
// wird alles erst in build().

// Merkt die TLS-Credentials; build() reicht sie an set_tls() weiter.
Client::Builder& Client::Builder::with_tls(TlsCredentials credentials)
{
    tls_ = std::move(credentials);
    return *this;
}

// Merkt KID und Schluessel; build() macht daraus per set_hmac() einen
// FixedCredentialProvider.
Client::Builder& Client::Builder::with_hmac(HmacCredentials credentials)
{
    hmac_ = std::move(credentials);
    return *this;
}

// Merkt einen eigenen Provider; build() setzt ihn NACH with_hmac(), er
// gewinnt also, wenn beides angegeben ist.
Client::Builder& Client::Builder::with_credential_provider(
    std::shared_ptr<CredentialProvider> provider)
{
    provider_ = std::move(provider);
    return *this;
}

// Merkt die erwartete device_id fuer die Identitaetspruefung der Session.
Client::Builder& Client::Builder::with_expected_device(std::string device_id)
{
    expected_device_ = std::move(device_id);
    return *this;
}

// Ersetzt die kompletten Optionen; eine per with_reconnect() gesetzte
// Policy bleibt davon unberuehrt und gewinnt in build().
Client::Builder& Client::Builder::with_options(ClientOptions options)
{
    options_ = std::move(options);
    return *this;
}

// Haelt die Policy getrennt von options_, damit die Reihenfolge von
// with_options() und with_reconnect() keine Rolle spielt.
Client::Builder& Client::Builder::with_reconnect(ReconnectPolicy policy)
{
    reconnect_ = policy;
    return *this;
}

// Merkt die OTA-Policy; ohne Aufruf bleibt der Zeiger leer und die Session
// verwendet ihre Vorgabe.
Client::Builder& Client::Builder::with_ota_policy(
    std::shared_ptr<protocol::OtaPolicy> policy)
{
    ota_ = std::move(policy);
    return *this;
}

// Merkt die Factory; build() verzichtet dann auf die TLS-Pflicht.
Client::Builder& Client::Builder::with_transport_factory(
    transport::DialerFactory factory)
{
    transport_factory_ = std::move(factory);
    return *this;
}

// Baut den Client und uebernimmt die gesammelte Konfiguration; jeder
// Konfigurationsfehler (Dateien, fehlende Credentials) kommt als Result.
Result<Client> Client::Builder::build()
{
    Client client{endpoint_};

    // Einfache Werte uebernehmen. ota_ und transport_factory_ werden dabei
    // aus dem Builder herausgemovt, ebenso unten tls_/hmac_/provider_ — ein
    // zweites build() auf demselben Builder hat diese Teile nicht mehr.
    if (options_) client.options() = *options_;
    if (reconnect_) client.options().reconnect = *reconnect_;
    client.security().set_expected_device_id(expected_device_);
    if (ota_) client.set_ota_policy(std::move(ota_));
    const bool custom_transport = static_cast<bool>(transport_factory_);
    if (custom_transport) client.set_transport_factory(std::move(transport_factory_));

    // Sicherheitsparameter setzen; set_tls() prueft die Dateien sofort.
    // Reihenfolge HMAC vor Provider: der Provider ueberschreibt den aus
    // dem HMAC-Schluessel abgeleiteten.
    if (tls_) {
        if (auto status = client.security().set_tls(std::move(*tls_)); !status) {
            return fail(status.error());
        }
    }
    if (hmac_) {
        if (auto status = client.security().set_hmac(std::move(*hmac_)); !status) {
            return fail(status.error());
        }
    }
    if (provider_) {
        if (auto status =
                client.security().set_credential_provider(std::move(provider_));
            !status) {
            return fail(status.error());
        }
    }

    // Konfigurationsfehler frueh melden, nicht erst beim connect().
    if (auto status = client.security().validate(!custom_transport); !status) {
        return fail(status.error());
    }
    return client;
}

// Liest die Zaehler immer auf dem IO-Thread: direkt, wenn der Aufrufer
// schon dort ist, sonst per post() und blockierendem Promise.
protocol::DispatcherMetrics Client::metrics() const
{
    // Kurz auf den IO-Thread huepfen — die Dispatcher-Container sind nicht
    // fuer Fremd-Thread-Zugriff synchronisiert.
    if (std::this_thread::get_id() == impl_->io_thread_id) {
        return impl_->current_metrics();
    }
    std::promise<protocol::DispatcherMetrics> promise;
    asio::post(impl_->io, [impl = impl_.get(), &promise] {
        promise.set_value(impl->current_metrics());
    });
    return promise.get_future().get();
}

}  // namespace fountainer
