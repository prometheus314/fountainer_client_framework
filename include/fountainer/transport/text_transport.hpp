// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Transportabstraktion (Konzept §22). Der Protokollkern kennt weder DNS
// noch TLS noch Sockets — nur "Textframe rein, Textframe raus".
//
// Implementierungen:
//   WssTransport           PC -> ESP32   (Dialer, dieses Repo)
//   AcceptedWssTransport   ESP32 -> Backend (spaeter, gleicher Kern)
//   FakeTransport          Tests
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <fountainer/result.hpp>

namespace fountainer::transport {

// Die Firmware erzwingt LOCAL_MAX_FRAME_SIZE = 4096 fuer EINGEHENDE Frames
// (local_buffer_pool.h) — groessere TX-Frames toeten die Session.
inline constexpr std::size_t kMaxTxFrameSize = 4096;

// Log-Batches duerfen bis ~24 KB Nutzdaten erreichen (task_com.c) — mit
// Envelope/Escaping ist 64 KiB die sichere Obergrenze (Konzept §16.3).
inline constexpr std::size_t kMaxRxFrameSize = 64 * 1024;

inline constexpr std::size_t kMaxTxQueue = 100;

// WebSocket-Close-Codes, die die Protokollschicht verwendet.
inline constexpr std::uint16_t kCloseNormal = 1000;
inline constexpr std::uint16_t kCloseProtocolError = 4000;
inline constexpr std::uint16_t kCloseAuthFailed = 4004;

class ITextTransport {
public:
    using ReceiveHandler = std::function<void(std::string_view)>;
    // Genau EINMAL pro geoeffnetem Transport. Der Error beschreibt, warum
    // geschlossen wurde (Domain Disconnected = regulaeres Ende).
    using CloseHandler = std::function<void(Error)>;
    using SendCompletion = std::function<void(Status)>;

    virtual ~ITextTransport() = default;

    // completion darf leer sein ("fire and forget"). Bei Ablehnung (Frame zu
    // gross, Queue voll, geschlossen) wird sie mit einem Fehler aufgerufen.
    virtual void async_send(std::string frame, SendCompletion completion) = 0;

    virtual void close(std::uint16_t code, std::string reason) = 0;

    virtual void set_receive_handler(ReceiveHandler handler) = 0;
    virtual void set_close_handler(CloseHandler handler) = 0;

    [[nodiscard]] virtual bool is_open() const noexcept = 0;
};

using TransportPtr = std::shared_ptr<ITextTransport>;

// Baut eine Verbindung auf. Fuer akzeptierte Backend-Verbindungen gibt es
// keinen Dialer — dort existiert der Transport bereits.
class ITransportDialer {
public:
    using OpenCompletion = std::function<void(Result<TransportPtr>)>;

    virtual ~ITransportDialer() = default;

    // Genau ein laufender Versuch pro Dialer-Instanz.
    virtual void async_open(OpenCompletion completion) = 0;

    // Bricht einen laufenden Versuch ab; completion wird mit Cancelled
    // aufgerufen.
    virtual void cancel() = 0;
};

// Fuehrt Arbeit auf dem IO-Thread des Clients aus. Eine alternative
// Transportimplementierung (Tests, Backend) liefert ihre Callbacks darueber,
// damit Session und Services nie von einem fremden Thread beruehrt werden.
using PostFn = std::function<void(std::function<void()>)>;

// Erzeugt pro Verbindungsrunde einen frischen Dialer. Der Client nutzt ohne
// Factory den WssTransport; mit Factory entfaellt die TLS-Pflicht, weil die
// Transportsicherheit dann Sache der Factory ist (FakeTransport in test/).
using DialerFactory =
    std::function<std::shared_ptr<ITransportDialer>(PostFn post)>;

}  // namespace fountainer::transport
