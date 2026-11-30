// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Laufzeitoptionen des Clients (Konzept §8/§21).
#pragma once

#include <algorithm>
#include <chrono>

#include <fountainer/protocol/dispatcher.hpp>

namespace fountainer {

// Automatischer Wiederaufbau nach einem Verbindungsverlust (greift erst
// nach einem erfolgreichen connect()). Exponentieller Backoff von
// initial_delay bis max_delay; mit jitter kommt bei Abstaenden ueber 1 s
// zufaellig bis zu einem Viertel dazu.
struct ReconnectPolicy {
    bool enabled = true;
    std::chrono::seconds initial_delay{1};
    std::chrono::seconds max_delay{60};
    // Authentisierungsfehler bekommen einen langen, festen Abstand — sonst
    // fuellt der Client die Auth-Failure-Strikes des Geraets.
    std::chrono::seconds authentication_delay{300};
    bool jitter = true;

    // Naechster Abstand OHNE Jitter: beim ersten Verlust initial_delay,
    // danach Verdopplung bis max_delay; Auth-Fehler immer der feste Abstand.
    // current = 0 heisst "erster Versuch seit dem letzten Ready".
    [[nodiscard]] std::chrono::seconds next_delay(std::chrono::seconds current,
                                                  bool authentication_failure) const
    {
        if (authentication_failure) return authentication_delay;
        if (current.count() <= 0) return initial_delay;
        return std::min(max_delay, current * 2);
    }
};

// Alle Zeit- und Lastparameter eines Clients; ueber Client::options() oder
// Builder::with_options() gesetzt.
struct ClientOptions {
    // Zeitlimit des WssTransport je Aufbauphase (DNS, TCP, TLS, WebSocket-
    // Handshake) — nicht fuer den gesamten Verbindungsaufbau.
    std::chrono::seconds connect_timeout{10};

    // WS-Transport-Keepalive (Half-Open-Erkennung); der Fountain-Keepalive
    // gegen das 300-s-Geraete-Idle-Timeout ist Sache des Pollers.
    std::chrono::seconds transport_idle_timeout{60};

    // Frist fuer den Fountain-Handshake (hello bis Session-Proof) ab
    // geoeffnetem Transport.
    std::chrono::milliseconds handshake_timeout{15000};
    // Antwortfrist fuer Requests ohne eigenes RequestSpec::timeout.
    std::chrono::milliseconds default_request_timeout{10000};

    ReconnectPolicy reconnect{};
    // Sende-Budget des Dispatchers (unterhalb der Firmwaregrenze halten).
    protocol::RateBudget rate_budget{};

    // Schaltet wd_fault/link_fault im DiagnosticsService frei (§15.2).
    bool enable_test_commands = false;
};

}  // namespace fountainer
