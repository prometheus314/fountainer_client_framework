// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Error model (concept §19): network errors are transported as VALUES, not
// as exceptions. A remote rejection ("status":"rejected") is NOT an Error
// but a WriteResult/CommandResult with applied() == false.
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace fountainer {

// Coarse classification for the application's retry/escalation decisions.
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

// The comments group by typical domain. RemoteRejected is used only by
// operations without a result object of their own.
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
    // Runtime
    RequestTimeout,
    Disconnected,
    NotConnected,
    InvalidState,
    Cancelled,
    RateLimited,
    DeviceBusy,
    // Miscellaneous
    RemoteRejected,
    NotSupported,
    Internal,
};

// Stable snake_case names for logs/CLI. Two codes differ from the
// enumerator: ReadOnlyDatapoint -> "read_only", ValueTooLong -> "too_long".
std::string_view to_string(ErrorDomain domain) noexcept;
std::string_view to_string(ErrorCode code) noexcept;

struct Error {
    ErrorDomain domain = ErrorDomain::Internal;
    ErrorCode code = ErrorCode::Internal;
    std::string message;

    // May the operation be retried without user intervention?
    bool retryable = false;

    std::optional<std::string> operation;      // "dp_read", "connect", ...
    std::optional<std::string> datapoint;      // affected datapoint
    std::optional<std::string> remote_detail;  // the device's wording

    // One-liner for logs/CLI:
    //   "domain/code: message [op=dp_read] [dp=Fon_...] [remote=...]"
    std::string to_string() const;
};

// General factory. retryable is derived from the domain: true for Dns,
// Tcp, Timeout, Disconnected and RateLimit, false otherwise.
Error make_error(ErrorDomain domain, ErrorCode code, std::string message);

Error config_error(ErrorCode code, std::string message);
// A non-empty datapoint ends up in Error::datapoint.
Error validation_error(ErrorCode code, std::string message,
                       std::string datapoint = {});
// End of an open request with a fixed message text; operation ends up in
// Error::operation. Timeout and Disconnected are retryable, Cancelled is not.

Error timeout_error(std::string operation);
Error disconnected_error(std::string operation);
Error cancelled_error(std::string operation);
Error protocol_error(ErrorCode code, std::string message);
Error internal_error(std::string message);

}  // namespace fountainer
