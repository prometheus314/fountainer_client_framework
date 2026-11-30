// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Runtime options of the client (concept §8/§21).
#pragma once

#include <algorithm>
#include <chrono>

#include <fountainer/protocol/dispatcher.hpp>

namespace fountainer {

// Only kicks in after a successful connect(). Exponential backoff; with
// jitter, delays above 1 s grow by up to a quarter.
struct ReconnectPolicy {
    bool enabled = true;
    std::chrono::seconds initial_delay{1};
    std::chrono::seconds max_delay{60};
    // Long and fixed — otherwise the client fills up the device's
    // auth-failure strikes.
    std::chrono::seconds authentication_delay{300};
    bool jitter = true;

    // Without jitter; current = 0 means "first attempt since the last Ready".
    [[nodiscard]] std::chrono::seconds next_delay(std::chrono::seconds current,
                                                  bool authentication_failure) const
    {
        if (authentication_failure) return authentication_delay;
        if (current.count() <= 0) return initial_delay;
        return std::min(max_delay, current * 2);
    }
};

struct ClientOptions {
    // Per phase (DNS, TCP, TLS, WS handshake), not for the connect as a whole.
    std::chrono::seconds connect_timeout{10};

    // WS transport keepalive (half-open detection); the Fountain keepalive
    // against the device's 300 s idle timeout is the poller's job.
    std::chrono::seconds transport_idle_timeout{60};

    // hello through session proof, from the moment the transport is open.
    std::chrono::milliseconds handshake_timeout{15000};
    // Response deadline for requests without their own RequestSpec::timeout.
    std::chrono::milliseconds default_request_timeout{10000};

    ReconnectPolicy reconnect{};
    // Keep below the firmware limit.
    protocol::RateBudget rate_budget{};

    // Enables wd_fault/link_fault in the DiagnosticsService (§15.2).
    bool enable_test_commands = false;
};

}  // namespace fountainer
