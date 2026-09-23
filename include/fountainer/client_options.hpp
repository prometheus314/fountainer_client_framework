// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Laufzeitoptionen des Clients (Konzept §8/§21).
#pragma once

#include <chrono>

#include <fountainer/protocol/dispatcher.hpp>

namespace fountainer {

struct ReconnectPolicy {
    bool enabled = true;
    std::chrono::seconds initial_delay{1};
    std::chrono::seconds max_delay{60};
    // Authentisierungsfehler bekommen einen langen, festen Abstand — sonst
    // fuellt der Client die Auth-Failure-Strikes des Geraets.
    std::chrono::seconds authentication_delay{300};
    bool jitter = true;
};

struct ClientOptions {
    std::chrono::seconds connect_timeout{10};

    // WS-Transport-Keepalive (Half-Open-Erkennung); der Fountain-Keepalive
    // gegen das 300-s-Geraete-Idle-Timeout ist Sache des Pollers.
    std::chrono::seconds transport_idle_timeout{60};

    std::chrono::milliseconds handshake_timeout{15000};
    std::chrono::milliseconds default_request_timeout{10000};

    ReconnectPolicy reconnect{};
    protocol::RateBudget rate_budget{};

    // Schaltet wd_fault/link_fault im DiagnosticsService frei (§15.2).
    bool enable_test_commands = false;
};

}  // namespace fountainer
