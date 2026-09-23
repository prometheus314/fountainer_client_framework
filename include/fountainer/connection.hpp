// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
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

std::string_view to_string(ClientState state) noexcept;

// Was das Geraet im hello ueber sich sagt, plus das Ergebnis der
// Authentisierungsverhandlung.
struct ConnectionInfo {
    std::string device_id;         // "esp32-a1b2c3d4e5f6"
    std::string serial;            // "000001C0C01FA82A" (Envelope-Feld)
    std::string firmware_version;
    std::string hardware_revision;
    std::string boot_reason;

    std::uint8_t protocol_version = 0;
    std::string auth_scheme;       // "hmac-sha256"
    std::string auth_scope;        // "control"
    std::string auth_kid;

    std::chrono::steady_clock::time_point established_at{};
};

}  // namespace fountainer
