// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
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

// Konkrete Fehlerursache; die Kommentare gruppieren nach typischer Domain.
// Remote-Ablehnungen einzelner Writes/Commands erscheinen hier NICHT (siehe
// oben) — RemoteRejected nutzen nur Operationen ohne eigenes Ergebnisobjekt.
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

// Stabiler snake_case-Name der Domain fuer Logs/CLI ("rate_limit").
std::string_view to_string(ErrorDomain domain) noexcept;
// Stabiler snake_case-Name des Codes ("request_timeout"). Zwei Codes weichen
// vom Enumeratornamen ab: ReadOnlyDatapoint -> "read_only", ValueTooLong ->
// "too_long".
std::string_view to_string(ErrorCode code) noexcept;

// Fehlerwert des Frameworks, transportiert in Result<T>. Reiner Wertetyp,
// frei kopierbar; domain ist die grobe Klasse, code die konkrete Ursache.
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

    // Einzeiler fuer Logs/CLI:
    //   "domain/code: message [op=dp_read] [dp=Fon_...] [remote=...]"
    std::string to_string() const;
};

// --- Fabriken fuer die haeufigen Faelle -------------------------------------

// Allgemeine Fabrik. retryable wird aus der Domain abgeleitet: true fuer
// Dns, Tcp, Timeout, Disconnected und RateLimit, sonst false.
Error make_error(ErrorDomain domain, ErrorCode code, std::string message);

// Domain Configuration (nicht retryable).
Error config_error(ErrorCode code, std::string message);
// Domain Validation (nicht retryable); ein nicht leerer datapoint landet in
// Error::datapoint.
Error validation_error(ErrorCode code, std::string message,
                       std::string datapoint = {});
// Die drei folgenden Fabriken beschreiben das Ende eines offenen Requests
// mit festem Meldungstext; operation landet in Error::operation.

// Timeout/RequestTimeout: keine Antwort innerhalb der Frist (retryable).
Error timeout_error(std::string operation);
// Disconnected/Disconnected: Verbindung ging waehrend des Requests verloren
// (retryable).
Error disconnected_error(std::string operation);
// Cancelled/Cancelled: Abbruch durch die Anwendung (nicht retryable).
Error cancelled_error(std::string operation);
// Domain Protocol (nicht retryable).
Error protocol_error(ErrorCode code, std::string message);
// Internal/Internal — Programmier- oder Verdrahtungsfehler (nicht retryable).
Error internal_error(std::string message);

}  // namespace fountainer
