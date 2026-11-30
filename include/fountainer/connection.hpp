// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Connection state and device identity (concept §3.3/§4 G).
// WSS-connected is NOT protocol-ready: the firmware accepts
// dp_write/command/log_* only in the Fountain state running (fp_session.c).
#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

namespace fountainer {

// Transport setup is currently reported only as Resolving (until the
// WebSocket is open); the finer phases are planned. Reconnecting = waiting
// time before the next attempt.
enum class ClientState {
    Disconnected,
    Resolving,
    TcpConnecting,
    TlsHandshaking,
    WebSocketHandshaking,
    FountainHandshaking,
    Ready,
    Reconnecting,
    Closing,
};

// snake_case name for logs/CLI ("disconnected", "tcp_connecting", ...).
std::string_view to_string(ClientState state) noexcept;

struct ConnectionInfo {
    std::string device_id;         // "esp32-XXXXXXXXXXXX"
    std::string serial;            // 16 hex digits (envelope field)
    std::string firmware_version;
    std::string hardware_revision;
    std::string boot_reason;

    std::uint8_t protocol_version = 0;
    std::string auth_scheme;       // "hmac-sha256"
    std::string auth_scope;        // "control"
    std::string auth_kid;

    // Time at which the session proof was verified.
    std::chrono::steady_clock::time_point established_at{};
};

}  // namespace fountainer
