// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Transport abstraction (concept §22): the protocol core only knows "text
// frame in, text frame out". Implementations: WssTransport (dialer, PC ->
// ESP32), FakeTransport (tests), later AcceptedWssTransport (backend).
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <fountainer/result.hpp>

namespace fountainer::transport {

// The firmware enforces LOCAL_MAX_FRAME_SIZE = 4096 for INCOMING frames
// (local_buffer_pool.h) — larger TX frames kill the session.
inline constexpr std::size_t kMaxTxFrameSize = 4096;

// Log batches may reach up to ~24 KB of payload (task_com.c) — with
// envelope/escaping, 64 KiB is the safe upper bound (concept §16.3).
inline constexpr std::size_t kMaxRxFrameSize = 64 * 1024;

// Above this, async_send() is rejected (SendQueueFull).
inline constexpr std::size_t kMaxTxQueue = 100;

inline constexpr std::uint16_t kCloseNormal = 1000;
inline constexpr std::uint16_t kCloseProtocolError = 4000;
inline constexpr std::uint16_t kCloseAuthFailed = 4004;

// Methods and handlers run on the implementation's executor (client: IO
// thread).
class ITextTransport {
public:
    // The view is only valid during the call.
    using ReceiveHandler = std::function<void(std::string_view)>;
    // Exactly ONCE per opened transport. The Error describes why it was
    // closed (domain Disconnected = regular end).
    using CloseHandler = std::function<void(Error)>;
    using SendCompletion = std::function<void(Status)>;

    virtual ~ITextTransport() = default;

    // completion may be empty; on rejection (frame too large, queue full,
    // closed) it receives the error.
    virtual void async_send(std::string frame, SendCompletion completion) = 0;

    // Repeated calls are allowed; the CloseHandler reports the end.
    virtual void close(std::uint16_t code, std::string reason) = 0;

    // Set right after opening; a new handler replaces the old one.
    virtual void set_receive_handler(ReceiveHandler handler) = 0;
    virtual void set_close_handler(CloseHandler handler) = 0;

    [[nodiscard]] virtual bool is_open() const noexcept = 0;
};

// The client and running asynchronous operations keep the transport alive.
using TransportPtr = std::shared_ptr<ITextTransport>;

// Accepted backend connections need no dialer.
class ITransportDialer {
public:
    using OpenCompletion = std::function<void(Result<TransportPtr>)>;

    virtual ~ITransportDialer() = default;

    // Exactly one attempt in progress per dialer instance.
    virtual void async_open(OpenCompletion completion) = 0;

    // completion is invoked with Cancelled.
    virtual void cancel() = 0;
};

// Runs work on the client's IO thread; alternative transports deliver
// their callbacks through it.
using PostFn = std::function<void(std::function<void()>)>;

// A fresh dialer per connection attempt. With a factory the TLS requirement
// is lifted — transport security is then the factory's responsibility.
using DialerFactory =
    std::function<std::shared_ptr<ITransportDialer>(PostFn post)>;

}  // namespace fountainer::transport
