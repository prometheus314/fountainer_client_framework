// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Fehlernamen, Error::to_string und Fehlerfabriken.
#include "fountainer/error.hpp"

#include <utility>

namespace fountainer {

// Stabiler Kleinbuchstaben-Name der Domain fuer Logs und Error::to_string.
// Der switch hat bewusst kein default, damit der Compiler bei einem neuen
// Enum-Wert warnt; das return dahinter faengt nur ungueltige Casts ab.
std::string_view to_string(ErrorDomain domain) noexcept
{
    switch (domain) {
    case ErrorDomain::Configuration:  return "configuration";
    case ErrorDomain::Dns:            return "dns";
    case ErrorDomain::Tcp:            return "tcp";
    case ErrorDomain::Tls:            return "tls";
    case ErrorDomain::WebSocket:      return "websocket";
    case ErrorDomain::Protocol:       return "protocol";
    case ErrorDomain::Authentication: return "authentication";
    case ErrorDomain::Validation:     return "validation";
    case ErrorDomain::Timeout:        return "timeout";
    case ErrorDomain::Disconnected:   return "disconnected";
    case ErrorDomain::RateLimit:      return "rate_limit";
    case ErrorDomain::Remote:         return "remote";
    case ErrorDomain::Cancelled:      return "cancelled";
    case ErrorDomain::Internal:       return "internal";
    }
    return "internal";
}

// Name des Fehlercodes in snake_case, gleiches Muster wie oben. Die Namen
// folgen nicht ueberall dem Enumerator (ReadOnlyDatapoint -> "read_only",
// ValueTooLong -> "too_long").
std::string_view to_string(ErrorCode code) noexcept
{
    switch (code) {
    case ErrorCode::MissingCredentials:       return "missing_credentials";
    case ErrorCode::InvalidEndpoint:          return "invalid_endpoint";
    case ErrorCode::InvalidOption:            return "invalid_option";
    case ErrorCode::FileNotReadable:          return "file_not_readable";
    case ErrorCode::ResolveFailed:            return "resolve_failed";
    case ErrorCode::ConnectFailed:            return "connect_failed";
    case ErrorCode::TlsHandshakeFailed:       return "tls_handshake_failed";
    case ErrorCode::CertificateRejected:      return "certificate_rejected";
    case ErrorCode::WebSocketHandshakeFailed: return "websocket_handshake_failed";
    case ErrorCode::TransportClosed:          return "transport_closed";
    case ErrorCode::FrameTooLarge:            return "frame_too_large";
    case ErrorCode::SendQueueFull:            return "send_queue_full";
    case ErrorCode::ProtocolMismatch:         return "protocol_mismatch";
    case ErrorCode::UnexpectedMessage:        return "unexpected_message";
    case ErrorCode::UnexpectedResponseType:   return "unexpected_response_type";
    case ErrorCode::MalformedMessage:         return "malformed_message";
    case ErrorCode::HandshakeFailed:          return "handshake_failed";
    case ErrorCode::AuthRejected:             return "auth_rejected";
    case ErrorCode::ReplayDetected:           return "replay_detected";
    case ErrorCode::UnknownKeyId:             return "unknown_key_id";
    case ErrorCode::UnknownDatapoint:         return "unknown_datapoint";
    case ErrorCode::ReadOnlyDatapoint:        return "read_only";
    case ErrorCode::TypeMismatch:             return "type_mismatch";
    case ErrorCode::OutOfRange:               return "out_of_range";
    case ErrorCode::ValueTooLong:             return "too_long";
    case ErrorCode::ConstraintViolation:      return "constraint_violation";
    case ErrorCode::EmptySelection:           return "empty_selection";
    case ErrorCode::RequestTimeout:           return "request_timeout";
    case ErrorCode::Disconnected:             return "disconnected";
    case ErrorCode::NotConnected:             return "not_connected";
    case ErrorCode::InvalidState:             return "invalid_state";
    case ErrorCode::Cancelled:                return "cancelled";
    case ErrorCode::RateLimited:              return "rate_limited";
    case ErrorCode::DeviceBusy:               return "device_busy";
    case ErrorCode::RemoteRejected:           return "remote_rejected";
    case ErrorCode::NotSupported:             return "not_supported";
    case ErrorCode::Internal:                 return "internal";
    }
    return "internal";
}

// Einzeilige Darstellung "domain/code: message [op=..] [dp=..] [remote=..]".
// Leere Message und nicht gesetzte optionale Felder entfallen; retryable
// wird nicht ausgegeben.
std::string Error::to_string() const
{
    std::string out(fountainer::to_string(domain));
    out += '/';
    out += fountainer::to_string(code);
    if (!message.empty()) {
        out += ": ";
        out += message;
    }
    if (operation) out += " [op=" + *operation + "]";
    if (datapoint) out += " [dp=" + *datapoint + "]";
    if (remote_detail) out += " [remote=" + *remote_detail + "]";
    return out;
}

namespace {

// Nur Domains, bei denen ein blinder Retry sinnvoll ist. Validation/
// Configuration/Authentication bleiben bewusst false — sie brauchen eine
// Aenderung durch die Anwendung.
bool default_retryable(ErrorDomain domain)
{
    switch (domain) {
    case ErrorDomain::Dns:
    case ErrorDomain::Tcp:
    case ErrorDomain::Timeout:
    case ErrorDomain::Disconnected:
    case ErrorDomain::RateLimit:
        return true;
    default:
        return false;
    }
}

}  // namespace

// Basisfabrik, auf der alle anderen aufbauen: setzt retryable aus der
// Domain vor. Aufrufer mit besserem Wissen ueberschreiben das Feld danach
// (z. B. der Transport bei temporaeren TLS-/WebSocket-Fehlern).
Error make_error(ErrorDomain domain, ErrorCode code, std::string message)
{
    Error e;
    e.domain = domain;
    e.code = code;
    e.message = std::move(message);
    e.retryable = default_retryable(domain);
    return e;
}

// Kurzform fuer Domain Configuration (nie retryable).
Error config_error(ErrorCode code, std::string message)
{
    return make_error(ErrorDomain::Configuration, code, std::move(message));
}

// Domain Validation; der Datenpunktname wird nur gesetzt, wenn er nicht
// leer ist, damit to_string() kein leeres "[dp=]" ausgibt.
Error validation_error(ErrorCode code, std::string message,
                       std::string datapoint)
{
    Error e = make_error(ErrorDomain::Validation, code, std::move(message));
    if (!datapoint.empty()) e.datapoint = std::move(datapoint);
    return e;
}

// Die drei folgenden Fabriken beschreiben das Ende eines offenen Requests
// mit festem Text; operation nennt den betroffenen Request.

// Keine Antwort innerhalb der Request-Frist; ueber die Domain retryable.
Error timeout_error(std::string operation)
{
    Error e = make_error(ErrorDomain::Timeout, ErrorCode::RequestTimeout,
                         "no response within the request deadline");
    e.operation = std::move(operation);
    return e;
}

// Verbindung ging verloren, waehrend der Request auf Antwort wartete;
// ueber die Domain retryable.
Error disconnected_error(std::string operation)
{
    Error e = make_error(ErrorDomain::Disconnected, ErrorCode::Disconnected,
                         "connection lost while the request was pending");
    e.operation = std::move(operation);
    return e;
}

// Abbruch durch die Anwendung selbst (z. B. disconnect() waehrend eines
// laufenden connect()); nicht retryable.
Error cancelled_error(std::string operation)
{
    Error e = make_error(ErrorDomain::Cancelled, ErrorCode::Cancelled,
                         "request cancelled");
    e.operation = std::move(operation);
    return e;
}

// Kurzform fuer Domain Protocol (nicht retryable).
Error protocol_error(ErrorCode code, std::string message)
{
    return make_error(ErrorDomain::Protocol, code, std::move(message));
}

// Domain und Code Internal: Fehlbenutzung oder verletzte Annahme der
// Bibliothek selbst, nicht retryable.
Error internal_error(std::string message)
{
    return make_error(ErrorDomain::Internal, ErrorCode::Internal,
                      std::move(message));
}

}  // namespace fountainer
