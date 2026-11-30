// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// WSS-Transport (Boost.Beast + OpenSSL) als ITextTransport-Implementierung.
// Aus dem frueheren WssClient hervorgegangen; die Reconnect-Entscheidung
// liegt jetzt eine Schicht hoeher (Client), nicht mehr hier.
//
// Threading: alle Methoden und Callbacks laufen auf dem Executor, mit dem
// der Dialer erzeugt wurde (Client: ein einzelner IO-Thread).
#pragma once

#include <chrono>
#include <deque>
#include <memory>
#include <string>

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>

#include <fountainer/endpoint.hpp>
#include <fountainer/security.hpp>
#include <fountainer/transport/text_transport.hpp>

namespace fountainer::transport {

// Zeitverhalten und Kennung eines WssTransport.
struct WssOptions {
    // Zeitlimit je Aufbauphase (DNS, TCP-Connect, TLS- und WS-Handshake).
    std::chrono::seconds connect_timeout{10};

    // WS-Keepalive: Beast pingt nach der halben Zeit und schliesst nach
    // Ablauf ohne Traffic (0 = aus). Noetig, weil ein hart resettetes Geraet
    // kein FIN/RST sendet (Half-Open-TCP, live beobachtet 2026-08-14).
    // ACHTUNG: ein WS-Ping zaehlt fuer die Firmware NICHT als Aktivitaet —
    // gegen deren 300-s-Idle-Timeout hilft nur der Fountain-Keepalive.
    std::chrono::seconds idle_timeout{60};

    // User-Agent-Header des WebSocket-Upgrade-Requests.
    std::string user_agent = "fountainer/0.2";
};

// Erzeugt eine TLS-Kontext-Instanz aus TlsCredentials. Wirft nicht — die
// Fehler kommen als Result zurueck, damit connect() sie melden kann.
[[nodiscard]] Result<std::shared_ptr<boost::asio::ssl::context>> make_ssl_context(
    const TlsCredentials& credentials);

// Dialer und Transport in einem Objekt: async_open() baut DNS -> TCP -> TLS
// -> WebSocket auf und liefert bei Erfolg sich selbst als TransportPtr.
// Lebt ueber shared_from_this, solange asynchrone Operationen laufen.
class WssTransport final : public ITextTransport,
                           public ITransportDialer,
                           public std::enable_shared_from_this<WssTransport> {
public:
    // Eine Instanz pro Verbindungsversuch (zweites async_open -> Internal).
    // ssl aus make_ssl_context(); identity_policy steuert den Hostname-Check.
    static std::shared_ptr<WssTransport> create(
        boost::asio::any_io_executor executor,
        std::shared_ptr<boost::asio::ssl::context> ssl, Endpoint endpoint,
        EndpointIdentityPolicy identity_policy, WssOptions options);

    // Trivial: laufende Operationen halten die Instanz am Leben.
    ~WssTransport() override;

    // --- ITransportDialer ---
    // Startet den Aufbau; completion erhaelt den offenen Transport oder
    // den Fehler der gescheiterten Stufe.
    void async_open(OpenCompletion completion) override;
    // Bricht den Aufbau (oder eine offene Verbindung) hart ab -> Cancelled.
    void cancel() override;

    // --- ITextTransport ---
    // Reiht einen Textframe ein (max. kMaxTxFrameSize Bytes, kMaxTxQueue
    // Eintraege); Ablehnungen gehen sofort an completion.
    void async_send(std::string frame, SendCompletion completion) override;
    // Offen: WebSocket-Close mit code/reason; im Aufbau: harter Abbruch.
    void close(std::uint16_t code, std::string reason) override;
    // Empfaenger fuer Textframes (Binaerframes werden verworfen).
    void set_receive_handler(ReceiveHandler handler) override;
    // Empfaenger fuer das Verbindungsende; feuert hoechstens einmal.
    void set_close_handler(CloseHandler handler) override;
    // true nur zwischen erfolgreichem Aufbau und close()/Verbindungsende.
    [[nodiscard]] bool is_open() const noexcept override;

private:
    // WebSocket ueber TLS ueber TCP (mit Beast-Timeouts).
    using WsStream = boost::beast::websocket::stream<
        boost::beast::ssl_stream<boost::beast::tcp_stream>>;

    // Lebensphase der Instanz: Aufbauschritte, Open, eigenes Schliessen
    // (Closing) und der Endzustand Closed.
    enum class Phase { Idle, Resolving, Connecting, TlsHandshake, WsHandshake,
                       Open, Closing, Closed };

    // Privat, weil die Instanz von Anfang an einem shared_ptr gehoeren muss
    // (create()).
    WssTransport(boost::asio::any_io_executor executor,
                 std::shared_ptr<boost::asio::ssl::context> ssl, Endpoint endpoint,
                 EndpointIdentityPolicy identity_policy, WssOptions options);

    // Abschluss-Handler der vier Aufbaustufen; jeder startet bei Erfolg die
    // naechste Stufe und ruft bei Fehler finish().
    // Stufe 1 (DNS) fertig: startet den TCP-Connect.
    void on_resolve(const boost::system::error_code& ec,
                    boost::asio::ip::tcp::resolver::results_type results);
    // Stufe 2 (TCP) fertig: SNI/Hostname-Check setzen, TLS-Handshake starten.
    void on_connect(const boost::system::error_code& ec,
                    const boost::asio::ip::tcp::endpoint& endpoint);
    // Stufe 3 (TLS) fertig: WebSocket konfigurieren, Upgrade starten.
    void on_tls_handshake(const boost::system::error_code& ec);
    // Stufe 4 (WebSocket) fertig: Transport an die OpenCompletion liefern
    // und die Leseschleife starten.
    void on_ws_handshake(const boost::system::error_code& ec);
    // Leseschleife: fordert die naechste Nachricht an (hoechstens ein Read).
    void do_read();
    // Ergebnis eines Reads: Textframe an den ReceiveHandler, dann weiter
    // lesen; Close/Fehler beenden die Verbindung.
    void on_read(const boost::system::error_code& ec, std::size_t bytes);
    // Schreibschleife: startet das Senden des vordersten Frames der
    // tx_queue_ (immer nur ein Write gleichzeitig).
    void begin_write();
    // Ergebnis eines Writes: Completion bedienen, naechsten Frame senden.
    void on_write(const boost::system::error_code& ec, std::size_t bytes);
    // Abschluss des eigenen WebSocket-Close.
    void on_close(const boost::system::error_code& ec);

    // Bricht den Verbindungsaufbau ab (ruft die OpenCompletion) bzw. beendet
    // eine offene Verbindung (ruft den CloseHandler) — jeweils genau einmal.
    void finish(Error error);
    // Schliesst den TCP-Socket hart (Fehler werden ignoriert).
    void shutdown_socket();

    boost::asio::any_io_executor executor_;
    std::shared_ptr<boost::asio::ssl::context> ssl_;
    boost::asio::ip::tcp::resolver resolver_;
    WsStream ws_;
    boost::asio::steady_timer resolve_timer_;
    boost::beast::flat_buffer rx_buffer_;

    Endpoint endpoint_;
    EndpointIdentityPolicy identity_policy_;
    WssOptions options_;

    Phase phase_ = Phase::Idle;
    bool user_close_ = false;

    // Ein wartender Sendeframe samt (optionaler) Completion.
    struct Outgoing {
        std::string frame;
        SendCompletion completion;
    };
    std::deque<Outgoing> tx_queue_;
    bool write_active_ = false;

    OpenCompletion open_completion_;
    ReceiveHandler receive_handler_;
    CloseHandler close_handler_;
};

}  // namespace fountainer::transport
