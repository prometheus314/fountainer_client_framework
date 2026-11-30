// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// WSS transport (Boost.Beast + OpenSSL); the reconnect decision lives one
// layer up (client). All methods and callbacks run on the dialer's
// executor (client: a single IO thread).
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

struct WssOptions {
    // Per connect phase (DNS, TCP connect, TLS and WS handshake).
    std::chrono::seconds connect_timeout{10};

    // WS keepalive (0 = off): ping after half the time, close after expiry
    // without traffic — a hard-reset device sends no FIN/RST. CAUTION: for the
    // firmware a WS ping does NOT count against its 300 s idle timeout.
    std::chrono::seconds idle_timeout{60};

    std::string user_agent = "fountainer/0.2";
};

// Does not throw — errors come back as a Result so connect() can report them.
[[nodiscard]] Result<std::shared_ptr<boost::asio::ssl::context>> make_ssl_context(
    const TlsCredentials& credentials);

// Dialer and transport in one: on success async_open() returns itself as
// TransportPtr. Kept alive via shared_from_this while operations are running.
class WssTransport final : public ITextTransport,
                           public ITransportDialer,
                           public std::enable_shared_from_this<WssTransport> {
public:
    // One instance per connection attempt (second async_open -> Internal).
    static std::shared_ptr<WssTransport> create(
        boost::asio::any_io_executor executor,
        std::shared_ptr<boost::asio::ssl::context> ssl, Endpoint endpoint,
        EndpointIdentityPolicy identity_policy, WssOptions options);

    ~WssTransport() override;

    void async_open(OpenCompletion completion) override;
    // Hard-aborts the connect (or an open connection) -> Cancelled.
    void cancel() override;

    // At most kMaxTxFrameSize bytes and kMaxTxQueue entries; rejections go
    // straight to completion.
    void async_send(std::string frame, SendCompletion completion) override;
    // Open: WebSocket close with code/reason; while connecting: hard abort.
    void close(std::uint16_t code, std::string reason) override;
    // Binary frames are discarded.
    void set_receive_handler(ReceiveHandler handler) override;
    void set_close_handler(CloseHandler handler) override;
    [[nodiscard]] bool is_open() const noexcept override;

private:
    using WsStream = boost::beast::websocket::stream<
        boost::beast::ssl_stream<boost::beast::tcp_stream>>;

    enum class Phase { Idle, Resolving, Connecting, TlsHandshake, WsHandshake,
                       Open, Closing, Closed };

    // Private: the instance must be owned by a shared_ptr from the start.
    WssTransport(boost::asio::any_io_executor executor,
                 std::shared_ptr<boost::asio::ssl::context> ssl, Endpoint endpoint,
                 EndpointIdentityPolicy identity_policy, WssOptions options);

    // Connect stages: on success the next stage, on error finish().
    void on_resolve(const boost::system::error_code& ec,
                    boost::asio::ip::tcp::resolver::results_type results);
    void on_connect(const boost::system::error_code& ec,
                    const boost::asio::ip::tcp::endpoint& endpoint);
    void on_tls_handshake(const boost::system::error_code& ec);
    void on_ws_handshake(const boost::system::error_code& ec);
    void do_read();
    void on_read(const boost::system::error_code& ec, std::size_t bytes);
    // Only ever one write at a time.
    void begin_write();
    void on_write(const boost::system::error_code& ec, std::size_t bytes);
    void on_close(const boost::system::error_code& ec);

    // Calls OpenCompletion (connecting) or CloseHandler (open) exactly once.
    void finish(Error error);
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
