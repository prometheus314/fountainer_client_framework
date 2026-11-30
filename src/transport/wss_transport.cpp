// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// WSS-Transport auf Boost.Beast/OpenSSL: Verbindungsaufbau, Lesen,
// Sendequeue, Close.
#include "fountainer/transport/wss_transport.hpp"

#include <utility>

#include <boost/asio/ip/address.hpp>
#include <boost/beast/http.hpp>
#include <boost/system/system_error.hpp>

#include <openssl/ssl.h>

#include "fountainer/logging/logger.hpp"

namespace fountainer::transport {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;
namespace http = beast::http;

namespace {

// Logger-Kategorie fuer alle Meldungen dieser Datei.
constexpr const char* kLogCat = "TRANSPORT";

// true, wenn host eine IPv4-/IPv6-Adresse in Textform ist (kein DNS-Name).
// Entscheidet in on_connect(), ob SNI gesetzt werden darf.
bool is_ip_literal(const std::string& host)
{
    boost::system::error_code ec;
    asio::ip::make_address(host, ec);
    return !ec;
}

// Baut einen Fehler und markiert ihn ausdruecklich als retryable: fuer
// temporaere Ursachen (Timeout, Reset, EOF), bei denen ein neuer
// Verbindungsversuch sinnvoll ist.
Error retryable_error(ErrorDomain domain, ErrorCode code, std::string message)
{
    Error error = make_error(domain, code, std::move(message));
    error.retryable = true;
    return error;
}

// Lehnt ein async_send() sofort ab: ruft die Completion (falls gesetzt)
// synchron mit dem Fehler; der Frame wird nicht eingereiht.
void reject_send(const ITextTransport::SendCompletion& completion, Error error)
{
    if (completion) completion(fail(std::move(error)));
}

// Ein TLS-Fehler aus der SSL-Kategorie ist praktisch immer ein Zertifikats-
// problem (falsche CA, abgelehntes Client-Zertifikat) — dafuer hilft kein
// schneller Retry. Alles andere (Timeout, Reset, EOF) ist temporaer.
Error tls_error(const boost::system::error_code& ec)
{
    if (ec.category() == asio::error::get_ssl_category()) {
        return make_error(ErrorDomain::Tls, ErrorCode::CertificateRejected,
                          "TLS handshake failed: " + ec.message());
    }
    return retryable_error(ErrorDomain::Tls, ErrorCode::TlsHandshakeFailed,
                           "TLS handshake failed: " + ec.message());
}

// Uebersetzt einen Fehler des WebSocket-Upgrades. Eine Ablehnung durch den
// Server (handshake_failed) bleibt nicht-retryable, alles andere (Timeout,
// Abbruch waehrend des Upgrades) gilt als temporaer. Der ErrorCode ist in
// beiden Faellen derselbe, nur Text und retryable unterscheiden sich.
Error ws_error(const boost::system::error_code& ec)
{
    if (ec == websocket::condition::handshake_failed) {
        // z. B. falscher Pfad oder kein Upgrade — Retry aendert nichts.
        return make_error(ErrorDomain::WebSocket,
                          ErrorCode::WebSocketHandshakeFailed,
                          "WebSocket handshake rejected: " + ec.message());
    }
    return retryable_error(ErrorDomain::WebSocket,
                           ErrorCode::WebSocketHandshakeFailed,
                           "WebSocket handshake failed: " + ec.message());
}

}  // namespace

// Baut den TLS-Client-Kontext (mindestens TLS 1.2). Die Asio-Aufrufe werfen
// bei unlesbaren/ungueltigen Dateien; das wird hier in einen
// Configuration-Fehler (FileNotReadable) umgesetzt. Ein Key, der nicht zum
// Zertifikat passt, wird schon hier erkannt statt erst im Handshake.
Result<std::shared_ptr<asio::ssl::context>> make_ssl_context(
    const TlsCredentials& credentials)
{
    // Erst die billige Pruefung (Pfade gesetzt, Dateien lesbar).
    if (auto status = credentials.validate(); !status) return fail(status.error());

    auto context = std::make_shared<asio::ssl::context>(asio::ssl::context::tls_client);
    try {
        context->set_options(asio::ssl::context::default_workarounds |
                             asio::ssl::context::no_sslv2 |
                             asio::ssl::context::no_sslv3 |
                             asio::ssl::context::no_tlsv1 |
                             asio::ssl::context::no_tlsv1_1);

        // Keine interaktive Passphrase-Abfrage: verschluesselte Keys werden
        // bewusst nicht unterstuetzt und schlagen sauber fehl.
        context->set_password_callback(
            [](std::size_t, asio::ssl::context::password_purpose) {
                return std::string();
            });

        // Serverpruefung: Regelfall ist die Kette gegen die konfigurierte
        // CA; nur mit UnsafeTlsOptions wird sie ganz abgeschaltet.
        if (credentials.unsafe().disable_peer_verification) {
            context->set_verify_mode(asio::ssl::verify_none);
            log::warn(kLogCat, "peer verification is DISABLED (UnsafeTlsOptions)");
        } else {
            context->set_verify_mode(asio::ssl::verify_peer);
            context->load_verify_file(credentials.ca_file());
        }

        // mTLS: Client-Zertifikat (ggf. mit Kette) und privaten Key laden
        // und pruefen, dass beide zusammenpassen.
        if (credentials.uses_mutual_tls()) {
            context->use_certificate_chain_file(credentials.certificate_file());
            context->use_private_key_file(credentials.key_file(),
                                          asio::ssl::context::pem);
            if (SSL_CTX_check_private_key(context->native_handle()) != 1) {
                return fail(config_error(
                    ErrorCode::MissingCredentials,
                    "client key does not match the client certificate"));
            }
        }
    } catch (const boost::system::system_error& e) {
        return fail(config_error(ErrorCode::FileNotReadable,
                                 std::string("TLS setup failed: ") + e.what()));
    }
    return context;
}

// Einziger Weg zu einer Instanz: der Konstruktor ist privat, weil alle
// asynchronen Handler shared_from_this() brauchen und das Objekt deshalb
// von Anfang an einem shared_ptr gehoeren muss.
std::shared_ptr<WssTransport> WssTransport::create(
    asio::any_io_executor executor, std::shared_ptr<asio::ssl::context> ssl,
    Endpoint endpoint, EndpointIdentityPolicy identity_policy, WssOptions options)
{
    return std::shared_ptr<WssTransport>(
        new WssTransport(std::move(executor), std::move(ssl), std::move(endpoint),
                         identity_policy, std::move(options)));
}

// Legt Resolver, WebSocket-Stream und Timer auf denselben Executor; es wird
// noch nichts geoeffnet. Der SSL-Kontext wird per shared_ptr gehalten, weil
// der Stream ihn nur referenziert.
WssTransport::WssTransport(asio::any_io_executor executor,
                           std::shared_ptr<asio::ssl::context> ssl,
                           Endpoint endpoint,
                           EndpointIdentityPolicy identity_policy,
                           WssOptions options)
    : executor_(std::move(executor)),
      ssl_(std::move(ssl)),
      resolver_(executor_),
      ws_(executor_, *ssl_),
      resolve_timer_(executor_),
      endpoint_(std::move(endpoint)),
      identity_policy_(identity_policy),
      options_(std::move(options))
{
}

// Nichts zu tun: laufende Operationen halten das Objekt ueber
// shared_from_this() am Leben, der Destruktor laeuft also erst danach.
WssTransport::~WssTransport() = default;

// Startet die Kette resolve -> TCP -> TLS -> WebSocket; jede Stufe ruft bei
// Fehler finish(), das die OpenCompletion genau einmal bedient.
void WssTransport::async_open(OpenCompletion completion)
{
    if (phase_ != Phase::Idle) {
        if (completion) {
            completion(fail(internal_error("transport already used — create a "
                                           "fresh instance per attempt")));
        }
        return;
    }
    open_completion_ = std::move(completion);
    phase_ = Phase::Resolving;

    log::info(kLogCat, "connecting to " + endpoint_.to_string());

    // Der Asio-Resolver hat keinen eigenen Timeout.
    resolve_timer_.expires_after(options_.connect_timeout);
    // Timer abgelaufen (nicht abgebrochen): Resolve abbrechen; on_resolve()
    // meldet das dann als Timeout.
    resolve_timer_.async_wait(
        [self = shared_from_this()](const boost::system::error_code& ec) {
            if (!ec) self->resolver_.cancel();
        });

    resolver_.async_resolve(
        endpoint_.host, std::to_string(endpoint_.port),
        beast::bind_front_handler(&WssTransport::on_resolve, shared_from_this()));
}

// Bricht einen laufenden Aufbau ab: finish() schliesst den Socket und ruft
// die OpenCompletion mit Cancelled; die noch ausstehenden Stufen-Handler
// laufen danach mit Fehler in ein bereits geschlossenes finish() (No-op).
// Wie alle Methoden nur auf dem Executor-Thread aufrufen — es gibt keine
// Sperre.
void WssTransport::cancel()
{
    if (phase_ == Phase::Closed || phase_ == Phase::Closing) return;
    user_close_ = true;
    resolve_timer_.cancel();
    resolver_.cancel();
    finish(cancelled_error("connect"));
}

// Stufe 1 fertig: DNS-Ergebnis. Ein abgebrochener Resolve stammt vom
// resolve_timer_ und wird deshalb als Timeout beschriftet. Bei Erfolg folgt
// der TCP-Connect ueber alle gelieferten Adressen mit eigenem Timeout.
void WssTransport::on_resolve(const boost::system::error_code& ec,
                              asio::ip::tcp::resolver::results_type results)
{
    resolve_timer_.cancel();
    // cancel()/close() kam, waehrend dieser Handler schon eingereiht war:
    // die Verbindung nicht wieder aufbauen.
    if (phase_ == Phase::Closed) return;
    if (ec) {
        finish(retryable_error(
            ErrorDomain::Dns, ErrorCode::ResolveFailed,
            (ec == asio::error::operation_aborted ? "DNS resolve timed out: "
                                                  : "DNS resolve failed: ") +
                ec.message()));
        return;
    }

    phase_ = Phase::Connecting;
    beast::get_lowest_layer(ws_).expires_after(options_.connect_timeout);
    beast::get_lowest_layer(ws_).async_connect(
        results,
        beast::bind_front_handler(&WssTransport::on_connect, shared_from_this()));
}

// Stufe 2 fertig: TCP steht. Bereitet den TLS-Handshake vor (SNI,
// Hostname-Pruefung je nach Identity-Policy) und startet ihn mit frischem
// Timeout auf dem TCP-Stream.
void WssTransport::on_connect(const boost::system::error_code& ec,
                              const asio::ip::tcp::endpoint& endpoint)
{
    // cancel()/close() kam, waehrend dieser Handler schon eingereiht war.
    if (phase_ == Phase::Closed) return;
    if (ec) {
        finish(retryable_error(ErrorDomain::Tcp, ErrorCode::ConnectFailed,
                               "TCP connect failed: " + ec.message()));
        return;
    }

    log::debug(kLogCat, "TCP connected to " + endpoint.address().to_string() + ":" +
                            std::to_string(endpoint.port()));

    SSL* const handle = ws_.next_layer().native_handle();
    const bool host_is_ip = is_ip_literal(endpoint_.host);

    // SNI ist fuer IP-Literale nicht zulaessig.
    if (!host_is_ip) {
        SSL_set_tlsext_host_name(handle, endpoint_.host.c_str());
    }

    // Namenspruefung durch OpenSSL gegen den konfigurierten Host; bei
    // ChainOnly bleibt es bei der Kettenpruefung aus dem SSL-Kontext.
    if (identity_policy_ == EndpointIdentityPolicy::VerifyDnsName) {
        SSL_set1_host(handle, endpoint_.host.c_str());
    } else {
        log::debug(kLogCat, "certificate-chain-only policy for " + endpoint_.host);
    }

    phase_ = Phase::TlsHandshake;
    beast::get_lowest_layer(ws_).expires_after(options_.connect_timeout);
    ws_.next_layer().async_handshake(
        asio::ssl::stream_base::client,
        beast::bind_front_handler(&WssTransport::on_tls_handshake,
                                  shared_from_this()));
}

// Stufe 3 fertig: TLS steht. Konfiguriert den WebSocket (Timeouts,
// Keepalive-Pings, maximale Empfangsgroesse, User-Agent/Subprotokoll im
// Upgrade-Request) und startet das Upgrade.
void WssTransport::on_tls_handshake(const boost::system::error_code& ec)
{
    // cancel()/close() kam, waehrend dieser Handler schon eingereiht war.
    if (phase_ == Phase::Closed) return;
    if (ec) {
        finish(tls_error(ec));
        return;
    }
    log::debug(kLogCat, "TLS established");

    // Ab hier steuert der WebSocket-Timeout, nicht der TCP-Stream.
    beast::get_lowest_layer(ws_).expires_never();

    // idle_timeout > 0 schaltet Beasts Keepalive-Pings ein; 0 deaktiviert
    // Idle-Ueberwachung und Pings.
    websocket::stream_base::timeout timeouts{};
    timeouts.handshake_timeout = options_.connect_timeout;
    if (options_.idle_timeout > std::chrono::seconds::zero()) {
        timeouts.idle_timeout = options_.idle_timeout;
        timeouts.keep_alive_pings = true;
    } else {
        timeouts.idle_timeout = websocket::stream_base::none();
        timeouts.keep_alive_pings = false;
    }
    ws_.set_option(timeouts);
    ws_.read_message_max(kMaxRxFrameSize);
    // Der Decorator ergaenzt den Upgrade-Request um User-Agent und, falls
    // konfiguriert, das Subprotokoll.
    ws_.set_option(websocket::stream_base::decorator(
        [subprotocol = endpoint_.subprotocol,
         agent = options_.user_agent](websocket::request_type& request) {
            request.set(http::field::user_agent, agent);
            if (!subprotocol.empty()) {
                request.set(http::field::sec_websocket_protocol, subprotocol);
            }
        }));

    phase_ = Phase::WsHandshake;
    ws_.async_handshake(
        endpoint_.host + ":" + std::to_string(endpoint_.port), endpoint_.path,
        beast::bind_front_handler(&WssTransport::on_ws_handshake,
                                  shared_from_this()));
}

// Stufe 4 fertig: WebSocket offen. Liefert sich selbst als TransportPtr an
// die OpenCompletion (die dort Receive-/Close-Handler setzt) und startet
// erst DANACH die Leseschleife, damit kein Frame ohne Handler ankommt.
void WssTransport::on_ws_handshake(const boost::system::error_code& ec)
{
    // cancel()/close() kam, waehrend dieser Handler schon eingereiht war.
    if (phase_ == Phase::Closed) return;
    if (ec) {
        finish(ws_error(ec));
        return;
    }

    phase_ = Phase::Open;
    log::debug(kLogCat, "WebSocket open");

    if (auto completion = std::exchange(open_completion_, nullptr)) {
        completion(Result<TransportPtr>(shared_from_this()));
    }
    do_read();
}

// Fordert die naechste komplette WebSocket-Nachricht an. Es ist immer
// hoechstens ein Read aktiv; on_read() ruft erneut hierher.
void WssTransport::do_read()
{
    ws_.async_read(rx_buffer_, beast::bind_front_handler(&WssTransport::on_read,
                                                        shared_from_this()));
}

// Ergebnis eines Reads. Close der Gegenstelle und Lesefehler beenden die
// Verbindung ueber finish(); Textnachrichten gehen synchron an den
// ReceiveHandler (die string_view gilt nur waehrend des Aufrufs),
// Binaernachrichten werden verworfen. Danach wird der Puffer geleert und
// weitergelesen, solange die Verbindung offen ist.
void WssTransport::on_read(const boost::system::error_code& ec, std::size_t bytes)
{
    // Nach finish() wird nichts mehr zugestellt (der Close-Handler lief schon).
    if (phase_ == Phase::Closed) return;
    // Sauberer WebSocket-Close (von der Gegenstelle oder Abschluss des
    // eigenen close()).
    if (ec == websocket::error::closed) {
        finish(make_error(ErrorDomain::Disconnected, ErrorCode::TransportClosed,
                        "peer closed the connection"));
        return;
    }
    if (ec) {
        if (user_close_) return;   // eigenes close() laeuft
        finish(retryable_error(ErrorDomain::Disconnected,
                               ErrorCode::TransportClosed,
                               "read failed: " + ec.message()));
        return;
    }

    if (ws_.got_text()) {
        const auto data = rx_buffer_.cdata();
        const std::string_view frame(static_cast<const char*>(data.data()),
                                     data.size());
        if (receive_handler_) receive_handler_(frame);
    } else {
        log::warn(kLogCat, "binary frame ignored (" + std::to_string(bytes) +
                               " bytes)");
    }

    rx_buffer_.consume(rx_buffer_.size());
    if (phase_ == Phase::Open) do_read();
}

// Frame in die Sendequeue (max. kMaxTxQueue); zu grosse Frames und
// Senden ohne offene Verbindung werden sofort mit Fehler beantwortet.
void WssTransport::async_send(std::string frame, SendCompletion completion)
{
    if (phase_ != Phase::Open) {
        reject_send(completion,
                    make_error(ErrorDomain::Disconnected, ErrorCode::NotConnected,
                               "transport is not open"));
        return;
    }
    if (frame.size() > kMaxTxFrameSize) {
        // Die Firmware schliesst bei zu grossen Frames die Session — hier
        // ablehnen ist deutlich freundlicher als sie zu verlieren.
        reject_send(completion,
                    make_error(ErrorDomain::Protocol, ErrorCode::FrameTooLarge,
                               "frame of " + std::to_string(frame.size()) +
                                   " bytes exceeds the device limit of " +
                                   std::to_string(kMaxTxFrameSize)));
        return;
    }
    if (tx_queue_.size() >= kMaxTxQueue) {
        reject_send(completion,
                    make_error(ErrorDomain::RateLimit, ErrorCode::SendQueueFull,
                               "transport send queue is full"));
        return;
    }

    tx_queue_.push_back(Outgoing{std::move(frame), std::move(completion)});
    if (!write_active_) begin_write();
}

// Startet das Schreiben des vordersten Queue-Eintrags als Textnachricht.
// Vorbedingung: Queue nicht leer, kein Write aktiv. Der Frame bleibt bis
// on_write() in der Queue, weil der Puffer auf ihn zeigt.
void WssTransport::begin_write()
{
    write_active_ = true;
    ws_.text(true);
    ws_.async_write(
        asio::buffer(tx_queue_.front().frame),
        beast::bind_front_handler(&WssTransport::on_write, shared_from_this()));
}

// Ergebnis eines Writes: Completion des gesendeten Frames bedienen und den
// naechsten starten, damit immer nur ein Write gleichzeitig laeuft. Ein
// Schreibfehler beendet die Verbindung, ausser ein eigenes close() laeuft
// bereits.
void WssTransport::on_write(const boost::system::error_code& ec, std::size_t)
{
    write_active_ = false;
    // Fehler: den betroffenen Frame abmelden (die Queue kann schon leer
    // sein, wenn finish() vorher lief), dann die Verbindung beenden.
    if (ec) {
        if (!tx_queue_.empty()) {
            auto pending = std::move(tx_queue_.front());
            tx_queue_.pop_front();
            if (pending.completion) {
                pending.completion(fail(make_error(ErrorDomain::Disconnected,
                                                   ErrorCode::TransportClosed,
                                                   "write failed: " + ec.message())));
            }
        }
        if (!user_close_) {
            finish(retryable_error(ErrorDomain::Disconnected,
                                   ErrorCode::TransportClosed,
                                   "write failed: " + ec.message()));
        }
        return;
    }

    // finish() kann die Queue schon geleert (und die Completions mit dem
    // Fehler bedient) haben, waehrend diese Erfolgsmeldung noch im
    // io_context wartete - dann gibt es nichts mehr abzumelden.
    if (tx_queue_.empty()) return;

    auto sent = std::move(tx_queue_.front());
    tx_queue_.pop_front();
    if (sent.completion) sent.completion(ok());

    if (!tx_queue_.empty() && phase_ == Phase::Open) begin_write();
}

// Eigenes Schliessen: waehrend des Aufbaus Abbruch, sonst WebSocket-Close;
// der CloseHandler kommt danach genau einmal.
void WssTransport::close(std::uint16_t code, std::string reason)
{
    if (phase_ == Phase::Closed || phase_ == Phase::Closing) return;
    user_close_ = true;

    // Noch im Aufbau: kein WebSocket-Close moeglich, also hart abbrechen;
    // das Ergebnis geht an die OpenCompletion.
    if (phase_ != Phase::Open) {
        resolve_timer_.cancel();
        resolver_.cancel();
        finish(make_error(ErrorDomain::Disconnected, ErrorCode::TransportClosed,
                        "closed during connect: " + reason));
        return;
    }

    // Offen: Close-Frame senden und auf die Antwort warten; ab jetzt lehnt
    // async_send() ab, und on_close() schliesst ab.
    phase_ = Phase::Closing;
    websocket::close_reason close_reason(static_cast<websocket::close_code>(code));
    close_reason.reason = reason;
    ws_.async_close(close_reason, beast::bind_front_handler(&WssTransport::on_close,
                                                            shared_from_this()));
}

// Abschluss des eigenen WebSocket-Close. Ein Fehler dabei wird nur geloggt;
// die Verbindung gilt in jedem Fall als regulaer beendet.
void WssTransport::on_close(const boost::system::error_code& ec)
{
    if (ec) log::debug(kLogCat, std::string("close finished with: ") + ec.message());
    finish(make_error(ErrorDomain::Disconnected, ErrorCode::TransportClosed,
                    "connection closed"));
}

// Zentraler Endpunkt jedes Fehler- und Schliesspfads; idempotent ueber
// Phase::Closed. Schliesst den Socket (das bricht alle noch laufenden
// Operationen ab), beantwortet wartende Sends und meldet das Ende entweder
// an die OpenCompletion oder — nur wenn die Verbindung offen war — an den
// CloseHandler.
void WssTransport::finish(Error error)
{
    const bool was_open = (phase_ == Phase::Open || phase_ == Phase::Closing);
    if (phase_ == Phase::Closed) return;
    phase_ = Phase::Closed;
    shutdown_socket();

    // Alles, was noch in der Sendequeue steht, bekommt denselben Fehler.
    auto pending = std::exchange(tx_queue_, {});
    for (auto& item : pending) {
        if (item.completion) item.completion(fail(error));
    }

    // Vor dem Open ist der Fehler das Ergebnis von async_open, danach das
    // Ende der Verbindung — nie beides.
    if (auto completion = std::exchange(open_completion_, nullptr)) {
        completion(Result<TransportPtr>(unexpected_t{std::move(error)}));
        return;
    }
    if (was_open) {
        if (auto handler = std::exchange(close_handler_, nullptr)) {
            handler(std::move(error));
        }
    }
}

// Schliesst den TCP-Socket hart, ohne TLS-Shutdown; Fehler werden
// ignoriert (der Socket kann schon zu oder nie geoeffnet gewesen sein).
void WssTransport::shutdown_socket()
{
    boost::system::error_code ignored;
    beast::get_lowest_layer(ws_).socket().close(ignored);
}

// Handler fuer eingehende Textframes; wird aus on_read() auf dem
// Executor-Thread gerufen. Ohne Handler werden Frames verworfen.
void WssTransport::set_receive_handler(ReceiveHandler handler)
{
    receive_handler_ = std::move(handler);
}

// Handler fuer das Ende der Verbindung; finish() entnimmt ihn beim Aufruf,
// er feuert also hoechstens einmal.
void WssTransport::set_close_handler(CloseHandler handler)
{
    close_handler_ = std::move(handler);
}

// Nur Phase::Open zaehlt: waehrend des Aufbaus und ab close() (Closing)
// ist der Transport fuer Sender nicht mehr offen.
bool WssTransport::is_open() const noexcept { return phase_ == Phase::Open; }

}  // namespace fountainer::transport
