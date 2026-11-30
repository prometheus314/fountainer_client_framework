// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Verbindungszustand und Geraeteidentitaet (Konzept §3.3/§4 G).
//
// Wichtig: WSS-connected ist NICHT Protocol-ready. Die Firmware akzeptiert
// dp_write/command/log_* erst im Fountain-Zustand running (fp_session.c) —
// deshalb gilt Client::connect() erst bei ClientState::Ready als erfolgreich.
#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

namespace fountainer {

// Verbindungszustand des Clients. Der Client meldet den Transportaufbau
// derzeit nur als Resolving (bis der WebSocket offen ist) und wechselt dann
// nach FountainHandshaking; die feineren Transportphasen sind als Zustaende
// vorgesehen. Reconnecting = Wartezeit vor dem naechsten Versuch.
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

// snake_case-Name fuer Logs/CLI ("disconnected", "tcp_connecting", ...).
std::string_view to_string(ClientState state) noexcept;

// Was das Geraet im hello ueber sich sagt, plus das Ergebnis der
// Authentisierungsverhandlung.
struct ConnectionInfo {
    std::string device_id;         // "esp32-XXXXXXXXXXXX"
    std::string serial;            // 16 Hex-Zeichen (Envelope-Feld)
    std::string firmware_version;
    std::string hardware_revision;
    std::string boot_reason;

    // protocol_version aus dem hello; auth_* nennen das ausgehandelte
    // Verfahren und die gewaehlte Key-ID.
    std::uint8_t protocol_version = 0;
    std::string auth_scheme;       // "hmac-sha256"
    std::string auth_scope;        // "control"
    std::string auth_kid;

    // Zeitpunkt, zu dem der Session-Proof verifiziert wurde.
    std::chrono::steady_clock::time_point established_at{};
};

}  // namespace fountainer
