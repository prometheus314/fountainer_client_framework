// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Fehlermodell des Frameworks (Konzept §19). Netzwerkfehler sind erwartbare
// Laufzeitzustaende und werden als WERTE transportiert, nicht als Exceptions.
//
// WICHTIG: Eine Remote-Rejection ("status":"rejected") ist KEIN Error —
// der Transport war erfolgreich. Sie erscheint als WriteResult/CommandResult
// mit applied() == false.
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace fountainer {

// Grobe Zuordnung fuer Retry-/Eskalationsentscheidungen der Anwendung.
enum class ErrorDomain {
    Configuration,
    Dns,
    Tcp,
    Tls,
    WebSocket,
    Protocol,
    Authentication,
    Validation,
    Timeout,
    Disconnected,
    RateLimit,
    Remote,
    Cancelled,
    Internal,
};

enum class ErrorCode {
    // Configuration
    MissingCredentials,
    InvalidEndpoint,
    InvalidOption,
    FileNotReadable,
    // Dns/Tcp/Tls/WebSocket
    ResolveFailed,
    ConnectFailed,
    TlsHandshakeFailed,
    CertificateRejected,
    WebSocketHandshakeFailed,
    TransportClosed,
    FrameTooLarge,
    SendQueueFull,
    // Protocol
    ProtocolMismatch,
    UnexpectedMessage,
    UnexpectedResponseType,
    MalformedMessage,
    HandshakeFailed,
    // Authentication
    AuthRejected,
    ReplayDetected,
    UnknownKeyId,
    // Validation
    UnknownDatapoint,
    ReadOnlyDatapoint,
    TypeMismatch,
    OutOfRange,
    ValueTooLong,
    ConstraintViolation,
    EmptySelection,
    // Laufzeit
    RequestTimeout,
    Disconnected,
    NotConnected,
    InvalidState,
    Cancelled,
    RateLimited,
    DeviceBusy,
    // Sonstiges
    RemoteRejected,
    NotSupported,
    Internal,
};

std::string_view to_string(ErrorDomain domain) noexcept;
std::string_view to_string(ErrorCode code) noexcept;

struct Error {
    ErrorDomain domain = ErrorDomain::Internal;
    ErrorCode code = ErrorCode::Internal;
    std::string message;

    // Darf die Operation ohne Zutun des Benutzers wiederholt werden?
    bool retryable = false;

    // Kontext, damit Fehler ohne Log-Korrelation lesbar bleiben.
    std::optional<std::string> operation;      // "dp_read", "connect", ...
    std::optional<std::string> datapoint;      // betroffener Datenpunkt
    std::optional<std::string> remote_detail;  // Wortlaut des Geraets

    // Einzeiler fuer Logs/CLI: "timeout/request_timeout: dp_read (Fon_...)"
    std::string to_string() const;
};

// --- Fabriken fuer die haeufigen Faelle -------------------------------------

Error make_error(ErrorDomain domain, ErrorCode code, std::string message);

Error config_error(ErrorCode code, std::string message);
Error validation_error(ErrorCode code, std::string message,
                       std::string datapoint = {});
Error timeout_error(std::string operation);
Error disconnected_error(std::string operation);
Error cancelled_error(std::string operation);
Error protocol_error(ErrorCode code, std::string message);
Error internal_error(std::string message);

}  // namespace fountainer
