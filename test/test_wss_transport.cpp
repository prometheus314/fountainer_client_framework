// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Tests fuer make_ssl_context() und WssTransport gegen einen In-Process-
// WSS-Server (Beast, 127.0.0.1) mit zur Laufzeit erzeugten Zertifikaten:
// mTLS-Handshake, Subprotocol, Senden/Empfangen, Frame-Limit, Close-Pfade,
// Abbruch und Fehlerklassen. Kein externes Netz, kein Geraet.
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>

#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <fountainer/transport/wss_transport.hpp>

using namespace fountainer;
using namespace fountainer::transport;
using namespace std::chrono_literals;

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;

namespace {

// --- Zertifikate --------------------------------------------------------------

// Selbstsigniertes CA:TRUE-Zertifikat (EC P-256), dient zugleich als CA,
// Server- und Client-Zertifikat. SAN: localhost + 127.0.0.1 (einstellbar).
struct TestPki {
    std::filesystem::path dir;
    std::string cert;
    std::string key;

    // Erzeugt Schluessel und Zertifikat (CN = name, 1 h gueltig) und legt
    // beide als <name>.crt.pem / <name>.key.pem im Verzeichnis base ab.
    // san: Inhalt der subjectAltName-Erweiterung.
    TestPki(const std::filesystem::path& base, const std::string& name,
            const char* san = "DNS:localhost,IP:127.0.0.1")
    {
        dir = base;
        cert = (dir / (name + ".crt.pem")).string();
        key = (dir / (name + ".key.pem")).string();

        EVP_PKEY* pkey = EVP_EC_gen("P-256");
        REQUIRE(pkey != nullptr);
        X509* x = X509_new();
        X509_set_version(x, 2);
        static long serial = 1;
        ASN1_INTEGER_set(X509_get_serialNumber(x), serial++);
        X509_gmtime_adj(X509_getm_notBefore(x), -60);
        X509_gmtime_adj(X509_getm_notAfter(x), 3600);
        X509_set_pubkey(x, pkey);
        X509_NAME* subject = X509_get_subject_name(x);
        X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char*>(name.c_str()), -1, -1, 0);
        X509_set_issuer_name(x, subject);

        X509V3_CTX ctx;
        X509V3_set_ctx_nodb(&ctx);
        X509V3_set_ctx(&ctx, x, x, nullptr, nullptr, 0);
        const std::pair<int, const char*> extensions[] = {
            {NID_basic_constraints, "critical,CA:TRUE"},
            {NID_subject_alt_name, san},
        };
        for (const auto& [nid, value] : extensions) {
            X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value);
            REQUIRE(ext != nullptr);
            X509_add_ext(x, ext, -1);
            X509_EXTENSION_free(ext);
        }
        REQUIRE(X509_sign(x, pkey, EVP_sha256()) > 0);

        FILE* f = std::fopen(cert.c_str(), "w");
        REQUIRE(f != nullptr);
        PEM_write_X509(f, x);
        std::fclose(f);
        f = std::fopen(key.c_str(), "w");
        REQUIRE(f != nullptr);
        PEM_write_PrivateKey(f, pkey, nullptr, nullptr, 0, nullptr, nullptr);
        std::fclose(f);

        X509_free(x);
        EVP_PKEY_free(pkey);
    }
};

// Legt ein eindeutiges Verzeichnis (PID + Zaehler) im System-Temp an.
std::filesystem::path make_temp_dir()
{
    static std::atomic<int> counter{0};
    auto dir = std::filesystem::temp_directory_path() /
               ("fountainer_wss_test_" + std::to_string(::getpid()) + "_" +
                std::to_string(counter++));
    std::filesystem::create_directories(dir);
    return dir;
}

// Temporaeres Verzeichnis fuer die Zertifikatsdateien eines Tests; wird im
// Destruktor samt Inhalt wieder geloescht.
struct TempDir {
    std::filesystem::path path = make_temp_dir();
    ~TempDir()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

// --- Server -------------------------------------------------------------------

// Synchroner Beast-WSS-Server fuer GENAU eine Verbindung: verlangt ein
// Client-Zertifikat, antwortet mit Subprotocol "fountain", echot Textframes;
// "close-me" schliesst serverseitig.
class EchoServer {
public:
    // Lauscht auf einem freien Port von 127.0.0.1, nimmt pki als eigenes
    // Zertifikat und als CA fuer Client-Zertifikate und startet den
    // Server-Thread.
    explicit EchoServer(const TestPki& pki)
        : ssl_(asio::ssl::context::tls_server),
          acceptor_(io_, tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0))
    {
        ssl_.use_certificate_chain_file(pki.cert);
        ssl_.use_private_key_file(pki.key, asio::ssl::context::pem);
        ssl_.load_verify_file(pki.cert);
        ssl_.set_verify_mode(asio::ssl::verify_peer | asio::ssl::verify_fail_if_no_peer_cert);
        thread_ = std::thread([this] { serve(); });
    }

    // Schliesst den Acceptor und wartet auf das Ende des Server-Threads.
    ~EchoServer()
    {
        boost::system::error_code ignored;
        acceptor_.close(ignored);
        if (thread_.joinable()) thread_.join();
    }

    // Vom Betriebssystem vergebener Port des Servers.
    std::uint16_t port() const { return acceptor_.local_endpoint().port(); }

    // Vom Client im Upgrade-Request angefragtes Sec-WebSocket-Protocol.
    std::string requested_subprotocol() const
    {
        std::lock_guard lock(mutex_);
        return subprotocol_;
    }
    // Pfad (Request-Target) des Upgrade-Requests.
    std::string requested_path() const
    {
        std::lock_guard lock(mutex_);
        return path_;
    }
    // Alle bisher vom Client empfangenen Textframes.
    std::vector<std::string> received() const
    {
        std::lock_guard lock(mutex_);
        return received_;
    }

private:
    // Server-Thread: eine Verbindung annehmen, TLS- und WebSocket-Handshake
    // (Upgrade-Request von Hand lesen, um Subprotocol und Pfad zu merken),
    // danach Echo-Schleife bis zum Fehler oder "close-me".
    void serve()
    {
        boost::system::error_code ec;
        tcp::socket socket(io_);
        acceptor_.accept(socket, ec);
        if (ec) return;
        websocket::stream<beast::ssl_stream<tcp::socket>> ws(std::move(socket), ssl_);
        ws.next_layer().handshake(asio::ssl::stream_base::server, ec);
        if (ec) return;

        beast::flat_buffer buffer;
        beast::http::request<beast::http::string_body> request;
        beast::http::read(ws.next_layer(), buffer, request, ec);
        if (ec) return;
        {
            std::lock_guard lock(mutex_);
            subprotocol_ = std::string(request[beast::http::field::sec_websocket_protocol]);
            path_ = std::string(request.target());
        }
        ws.set_option(websocket::stream_base::decorator(
            [](websocket::response_type& response) {
                response.set(beast::http::field::sec_websocket_protocol, "fountain");
            }));
        ws.accept(request, ec);
        if (ec) return;

        for (;;) {
            beast::flat_buffer frame;
            ws.read(frame, ec);
            if (ec) return;
            const std::string text = beast::buffers_to_string(frame.data());
            {
                std::lock_guard lock(mutex_);
                received_.push_back(text);
            }
            if (text == "close-me") {
                ws.close(websocket::close_code::normal, ec);
                // Restliche Frames bis zum Close-Ack lesen.
                beast::flat_buffer drain;
                while (!ec) ws.read(drain, ec);
                return;
            }
            ws.text(true);
            ws.write(asio::buffer("echo:" + text), ec);
            if (ec) return;
        }
    }

    asio::io_context io_;
    asio::ssl::context ssl_;
    tcp::acceptor acceptor_;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::string subprotocol_;
    std::string path_;
    std::vector<std::string> received_;
};

// --- Client-Seite -----------------------------------------------------------

// IO-Thread fuer den Transport (wie im Client: ein Thread, alles darauf).
struct ClientIo {
    asio::io_context io;
    asio::executor_work_guard<asio::io_context::executor_type> guard = asio::make_work_guard(io);
    std::thread thread{[this] { io.run(); }};

    // Stoppt den io_context und wartet auf den Thread.
    ~ClientIo()
    {
        guard.reset();
        io.stop();
        if (thread.joinable()) thread.join();
    }

    // Fuehrt f auf dem IO-Thread aus (Transport-Aufrufe gehoeren dorthin).
    template <typename F>
    void post(F&& f) { asio::post(io, std::forward<F>(f)); }
};

// Erzeugt einen noch nicht geoeffneten WssTransport nach 127.0.0.1:port mit
// den gegebenen TLS-Credentials und deren Identitaetspolicy; Idle-Timeout
// aus, Connect-Timeout einstellbar.
std::shared_ptr<WssTransport> make_transport(ClientIo& cio, const TlsCredentials& tls,
                                             std::uint16_t port,
                                             std::chrono::seconds timeout = 5s)
{
    auto ssl = make_ssl_context(tls);
    REQUIRE(ssl.has_value());
    WssOptions options;
    options.connect_timeout = timeout;
    options.idle_timeout = 0s;
    return WssTransport::create(cio.io.get_executor(), *ssl, Endpoint{"127.0.0.1", port},
                                tls.identity_policy(), options);
}

// Ruft async_open auf dem IO-Thread und wartet blockierend (max. 10 s) auf
// das Ergebnis.
Result<TransportPtr> open(ClientIo& cio, const std::shared_ptr<WssTransport>& transport)
{
    std::promise<Result<TransportPtr>> promise;
    cio.post([&] {
        transport->async_open([&](Result<TransportPtr> r) { promise.set_value(std::move(r)); });
    });
    auto future = promise.get_future();
    REQUIRE(future.wait_for(10s) == std::future_status::ready);
    return future.get();
}

// Ruft async_send auf dem IO-Thread und wartet blockierend (max. 10 s) auf
// den Sende-Status.
Status send(ClientIo& cio, const std::shared_ptr<WssTransport>& transport, std::string frame)
{
    std::promise<Status> promise;
    cio.post([&, frame = std::move(frame)]() mutable {
        transport->async_send(std::move(frame), [&](Status s) { promise.set_value(std::move(s)); });
    });
    auto future = promise.get_future();
    REQUIRE(future.wait_for(10s) == std::future_status::ready);
    return future.get();
}

// Freier Port ohne Listener (Bind, Port merken, schliessen).
std::uint16_t closed_port()
{
    asio::io_context io;
    tcp::acceptor acceptor(io, tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0));
    return acceptor.local_endpoint().port();
}

}  // namespace

// make_ssl_context() mit zwei unabhaengigen Zertifikaten a und b: gueltige
// mTLS- und reine Server-Credentials ergeben einen Kontext. Fehlende
// Schluesseldatei und eine CA-Datei ohne PEM-Inhalt liefern FileNotReadable,
// ein Schluessel, der nicht zum Zertifikat gehoert, einen Configuration-
// Fehler. Mit abgeschalteter Peer-Pruefung ist keine CA-Datei noetig.
TEST_CASE("make_ssl_context validates files and the key/certificate pair")
{
    TempDir tmp;
    TestPki a(tmp.path, "a");
    TestPki b(tmp.path, "b");

    // Gutfaelle: mTLS (a als CA und Client-Zertifikat) und nur CA.
    auto good = make_ssl_context(TlsCredentials::mutual_tls(a.cert, a.cert, a.key));
    REQUIRE(good.has_value());
    CHECK(*good != nullptr);

    auto server_only = make_ssl_context(TlsCredentials::server_only(a.cert));
    CHECK(server_only.has_value());

    // Schluesseldatei existiert nicht.
    auto missing = make_ssl_context(TlsCredentials::mutual_tls(a.cert, a.cert, (tmp.path / "nope").string()));
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().code == ErrorCode::FileNotReadable);

    // Schluessel passt nicht zum Zertifikat.
    auto mismatch = make_ssl_context(TlsCredentials::mutual_tls(a.cert, a.cert, b.key));
    REQUIRE_FALSE(mismatch.has_value());
    CHECK(mismatch.error().domain == ErrorDomain::Configuration);

    // Kein PEM: Beast/OpenSSL-Fehler wird als FileNotReadable gemeldet.
    const auto garbage = (tmp.path / "garbage.pem").string();
    { FILE* f = std::fopen(garbage.c_str(), "w"); std::fputs("not a cert", f); std::fclose(f); }
    auto bad_ca = make_ssl_context(TlsCredentials::server_only(garbage));
    REQUIRE_FALSE(bad_ca.has_value());
    CHECK(bad_ca.error().code == ErrorCode::FileNotReadable);

    // Unsicherer Modus braucht keine CA-Datei.
    auto unsafe_tls = TlsCredentials::server_only("");
    unsafe_tls.set_unsafe_options({.disable_peer_verification = true});
    CHECK(make_ssl_context(unsafe_tls).has_value());
}

// Gutfall gegen den Echo-Server: async_open gelingt mit Client-Zertifikat
// und fragt Subprotocol "fountain" auf Pfad "/ws" an; ein zweites async_open
// ist ein Internal-Fehler. Ein gesendeter Textframe kommt als Echo beim
// Receive-Handler an. Frames ueber kMaxTxFrameSize werden lokal mit
// FrameTooLarge abgelehnt, genau die Grenze geht durch. close() meldet
// TransportClosed genau einmal an den Close-Handler, ist wiederholbar, und
// Senden danach ergibt NotConnected.
TEST_CASE("WssTransport opens with mTLS, negotiates the subprotocol and exchanges text frames")
{
    TempDir tmp;
    TestPki pki(tmp.path, "pki");
    EchoServer server(pki);
    ClientIo cio;

    const auto tls = TlsCredentials::mutual_tls(pki.cert, pki.cert, pki.key,
                                                EndpointIdentityPolicy::VerifyCertificateChainOnly);
    auto transport = make_transport(cio, tls, server.port());

    // Handler registrieren: empfangene Frames sammeln, Close-Aufrufe
    // zaehlen und den ersten Close-Fehler festhalten.
    std::mutex mutex;
    std::vector<std::string> received;
    std::promise<void> got_echo;
    std::promise<Error> closed;
    std::atomic<int> close_calls{0};
    cio.post([&] {
        transport->set_receive_handler([&](std::string_view frame) {
            std::lock_guard lock(mutex);
            received.emplace_back(frame);
            if (received.size() == 1) got_echo.set_value();
        });
        transport->set_close_handler([&](Error e) {
            if (close_calls++ == 0) closed.set_value(std::move(e));
        });
    });
    CHECK_FALSE(transport->is_open());

    // Oeffnen: TLS- und WebSocket-Handshake, Upgrade-Request pruefen.
    auto opened = open(cio, transport);
    REQUIRE(opened.has_value());
    CHECK(opened->get() == transport.get());
    CHECK(transport->is_open());
    CHECK(server.requested_subprotocol() == "fountain");
    CHECK(server.requested_path() == "/ws");

    // Zweites async_open auf derselben Instanz ist ein Fehler.
    auto again = open(cio, transport);
    REQUIRE_FALSE(again.has_value());
    CHECK(again.error().code == ErrorCode::Internal);

    // Senden und Echo empfangen.
    REQUIRE(send(cio, transport, "ping").has_value());
    REQUIRE(got_echo.get_future().wait_for(5s) == std::future_status::ready);
    {
        std::lock_guard lock(mutex);
        CHECK(received.front() == "echo:ping");
    }

    // Frame-Limit der Firmware: groessere Frames werden lokal abgelehnt.
    auto too_large = send(cio, transport, std::string(kMaxTxFrameSize + 1, 'x'));
    REQUIRE_FALSE(too_large.has_value());
    CHECK(too_large.error().code == ErrorCode::FrameTooLarge);
    CHECK(send(cio, transport, std::string(kMaxTxFrameSize, 'y')).has_value());

    // Eigenes close(): Close-Handler genau einmal, danach nicht mehr offen.
    cio.post([&] { transport->close(kCloseNormal, "test done"); });
    auto close_future = closed.get_future();
    REQUIRE(close_future.wait_for(5s) == std::future_status::ready);
    CHECK(close_future.get().code == ErrorCode::TransportClosed);
    CHECK_FALSE(transport->is_open());

    // Nach dem Close: Senden scheitert, ein weiteres close() loest keinen
    // zweiten Handler-Aufruf aus.
    auto after_close = send(cio, transport, "late");
    REQUIRE_FALSE(after_close.has_value());
    CHECK(after_close.error().code == ErrorCode::NotConnected);
    cio.post([&] { transport->close(kCloseNormal, "again"); });   // idempotent
    std::this_thread::sleep_for(50ms);
    CHECK(close_calls == 1);
}

// Schliesst die Gegenstelle die Verbindung (der Server tut das auf den
// Frame "close-me" hin), bekommt der Close-Handler einen Fehler der Domaene
// Disconnected mit Code TransportClosed, und der Transport ist nicht mehr
// offen.
TEST_CASE("WssTransport reports a peer close through the close handler")
{
    TempDir tmp;
    TestPki pki(tmp.path, "pki");
    EchoServer server(pki);
    ClientIo cio;
    auto transport = make_transport(
        cio, TlsCredentials::mutual_tls(pki.cert, pki.cert, pki.key,
                                        EndpointIdentityPolicy::VerifyCertificateChainOnly),
        server.port());

    std::promise<Error> closed;
    cio.post([&] { transport->set_close_handler([&](Error e) { closed.set_value(std::move(e)); }); });
    REQUIRE(open(cio, transport).has_value());
    REQUIRE(send(cio, transport, "close-me").has_value());

    auto future = closed.get_future();
    REQUIRE(future.wait_for(5s) == std::future_status::ready);
    const Error error = future.get();
    CHECK(error.domain == ErrorDomain::Disconnected);
    CHECK(error.code == ErrorCode::TransportClosed);
    CHECK_FALSE(transport->is_open());
}

// Mit der Policy VerifyDnsName wird das Serverzertifikat gegen den Host des
// Endpoints geprueft. Gutfall: Endpoint 127.0.0.1 passt zum IP-SAN des
// Testzertifikats, das Oeffnen gelingt. Der Negativfall steht im Test
// darunter.
TEST_CASE("WssTransport verifies the DNS name or IP SAN under VerifyDnsName")
{
    TempDir tmp;
    TestPki pki(tmp.path, "pki");
    EchoServer server(pki);
    ClientIo cio;
    // Zertifikat traegt IP:127.0.0.1 -> Hostname-Pruefung besteht.
    auto transport = make_transport(
        cio, TlsCredentials::mutual_tls(pki.cert, pki.cert, pki.key, EndpointIdentityPolicy::VerifyDnsName),
        server.port());
    auto opened = open(cio, transport);
    REQUIRE(opened.has_value());
    cio.post([&] { transport->close(kCloseNormal, "bye"); });
}

// Negativfall der Namenspruefung: Die Kette ist gueltig (der Client vertraut
// dem Zertifikat), aber der SAN nennt nur einen fremden Namen und nicht
// 127.0.0.1. Unter VerifyDnsName muss das Oeffnen mit Tls/CertificateRejected
// scheitern; dasselbe Zertifikat wird unter VerifyCertificateChainOnly
// akzeptiert - der Unterschied ist also wirklich die Namenspruefung.
TEST_CASE("WssTransport rejects a certificate whose SAN does not match the host")
{
    TempDir tmp;
    TestPki pki(tmp.path, "wrongname", "DNS:other.invalid");
    ClientIo cio;

    SECTION("VerifyDnsName rejects the mismatch")
    {
        EchoServer server(pki);
        auto transport = make_transport(
            cio, TlsCredentials::mutual_tls(pki.cert, pki.cert, pki.key,
                                            EndpointIdentityPolicy::VerifyDnsName),
            server.port());
        auto opened = open(cio, transport);
        REQUIRE_FALSE(opened.has_value());
        CHECK(opened.error().domain == ErrorDomain::Tls);
        CHECK(opened.error().code == ErrorCode::CertificateRejected);
    }

    SECTION("VerifyCertificateChainOnly accepts the same certificate")
    {
        EchoServer server(pki);
        auto transport = make_transport(
            cio, TlsCredentials::mutual_tls(pki.cert, pki.cert, pki.key,
                                            EndpointIdentityPolicy::VerifyCertificateChainOnly),
            server.port());
        auto opened = open(cio, transport);
        REQUIRE(opened.has_value());
        cio.post([&] { transport->close(kCloseNormal, "bye"); });
    }
}

// Fehlerklassen beim Oeffnen und Randfaelle ohne Verbindung; die Einordnung
// (Domaene, Code, retryable) steuert spaeter das Reconnect-Verhalten. Zwei
// unabhaengige Zertifikate: server_pki fuer den Server, other als fremde CA.
TEST_CASE("WssTransport classifies certificate, TCP and cancellation failures")
{
    TempDir tmp;
    TestPki server_pki(tmp.path, "server");
    TestPki other(tmp.path, "other");
    ClientIo cio;

    // Client vertraut nur "other": das Serverzertifikat faellt durch die
    // Kettenpruefung -> Tls/CertificateRejected, nicht wiederholbar.
    SECTION("server certificate from a foreign CA is rejected as not retryable")
    {
        EchoServer server(server_pki);
        auto transport = make_transport(
            cio, TlsCredentials::mutual_tls(other.cert, other.cert, other.key,
                                            EndpointIdentityPolicy::VerifyCertificateChainOnly),
            server.port());
        auto opened = open(cio, transport);
        REQUIRE_FALSE(opened.has_value());
        CHECK(opened.error().domain == ErrorDomain::Tls);
        CHECK(opened.error().code == ErrorCode::CertificateRejected);
        CHECK_FALSE(opened.error().retryable);
    }

    // Port ohne Listener: Tcp/ConnectFailed, wiederholbar.
    SECTION("refused TCP connection is a retryable ConnectFailed")
    {
        auto transport = make_transport(
            cio, TlsCredentials::mutual_tls(server_pki.cert, server_pki.cert, server_pki.key), closed_port());
        auto opened = open(cio, transport);
        REQUIRE_FALSE(opened.has_value());
        CHECK(opened.error().domain == ErrorDomain::Tcp);
        CHECK(opened.error().code == ErrorCode::ConnectFailed);
        CHECK(opened.error().retryable);
    }

    // cancel() bei haengendem Verbindungsaufbau (Connect-Timeout 30 s, also
    // nicht der Ausloeser): die Open-Completion kommt zeitnah mit Cancelled.
    SECTION("cancel() during the TLS handshake completes the open with Cancelled")
    {
        // Listener, der nie antwortet: der TLS-Handshake haengt.
        asio::io_context silent_io;
        tcp::acceptor silent(silent_io, tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0));
        auto transport = make_transport(
            cio, TlsCredentials::mutual_tls(server_pki.cert, server_pki.cert, server_pki.key),
            silent.local_endpoint().port(), 30s);

        std::promise<Result<TransportPtr>> promise;
        cio.post([&] {
            transport->async_open([&](Result<TransportPtr> r) { promise.set_value(std::move(r)); });
        });
        std::this_thread::sleep_for(200ms);
        cio.post([&] { transport->cancel(); });
        auto future = promise.get_future();
        REQUIRE(future.wait_for(5s) == std::future_status::ready);
        auto opened = future.get();
        REQUIRE_FALSE(opened.has_value());
        CHECK(opened.error().code == ErrorCode::Cancelled);
        CHECK_FALSE(transport->is_open());
    }

    // Nie geoeffneter Transport: send() liefert NotConnected, close() kehrt
    // ohne Wirkung zurueck.
    SECTION("close() before open is harmless and send() reports NotConnected")
    {
        auto transport = make_transport(
            cio, TlsCredentials::mutual_tls(server_pki.cert, server_pki.cert, server_pki.key), closed_port());
        auto refused = send(cio, transport, "x");
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == ErrorCode::NotConnected);
        std::promise<void> done;
        cio.post([&] { transport->close(kCloseNormal, "never opened"); done.set_value(); });
        CHECK(done.get_future().wait_for(2s) == std::future_status::ready);
        CHECK_FALSE(transport->is_open());
    }
}

// cancel() zu beliebigen Zeitpunkten des Verbindungsaufbaus (DNS, TCP, TLS,
// WebSocket-Upgrade oder schon offen): ein bereits eingereihter Handler der
// naechsten Aufbaustufe darf den Transport danach nicht wieder oeffnen. Die
// Open-Completion kommt in jedem Fall genau einmal, und nach dem Abbruch
// ist der Transport zu.
TEST_CASE("cancel() at any stage of the connect leaves the transport closed")
{
    TempDir tmp;
    TestPki pki(tmp.path, "server");
    EchoServer server(pki);
    ClientIo cio;

    for (const auto delay : {0us, 100us, 300us, 600us, 1000us, 1500us, 2500us, 4000us,
                             6000us, 10000us}) {
        auto transport = make_transport(
            cio, TlsCredentials::mutual_tls(pki.cert, pki.cert, pki.key,
                                            EndpointIdentityPolicy::VerifyCertificateChainOnly),
            server.port());
        std::atomic<int> completions{0};
        std::promise<void> opened;
        cio.post([&] {
            transport->async_open([&](Result<TransportPtr>) {
                if (++completions == 1) opened.set_value();
            });
        });
        std::this_thread::sleep_for(delay);
        cio.post([&] { transport->cancel(); });
        REQUIRE(opened.get_future().wait_for(10s) == std::future_status::ready);

        // Alles abarbeiten lassen, was zum Zeitpunkt des Abbruchs noch
        // eingereiht war.
        std::this_thread::sleep_for(50ms);
        std::promise<void> drained;
        cio.post([&] { drained.set_value(); });
        REQUIRE(drained.get_future().wait_for(10s) == std::future_status::ready);
        CHECK(completions == 1);
        CHECK_FALSE(transport->is_open());
    }
}
