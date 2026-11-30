// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// OTA decision in the handshake (concept §17): after hello_ack the device
// sends a signed ota_check that the controller MUST answer — otherwise the
// session never starts. Locally always ota_none: local_protocol.c sets
// on_ota to NULL, an ota_available would not start an OTA job.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <variant>

#include <fountainer/connection.hpp>

namespace fountainer::protocol {

struct OtaCheck {
    std::string current_version;
    std::string hw_rev;
};

struct NoUpdate {};

// The fields go unchanged into the signed ota_available message.
struct OtaAvailable {
    std::string version;
    std::string url;
    std::string sha256;
    std::uint64_t size = 0;
};

using OtaDecision = std::variant<NoUpdate, OtaAvailable>;

// check() runs at most once per connection on the session's thread (client:
// IO thread) — do not block.
class OtaPolicy {
public:
    virtual ~OtaPolicy() = default;
    virtual OtaDecision check(const ConnectionInfo& device, const OtaCheck& request) = 0;
};

// Default for local maintenance connections.
class NoUpdatePolicy final : public OtaPolicy {
public:
    OtaDecision check(const ConnectionInfo&, const OtaCheck&) override
    {
        return NoUpdate{};
    }
};

inline std::shared_ptr<OtaPolicy> no_update_policy()
{
    return std::make_shared<NoUpdatePolicy>();
}

}  // namespace fountainer::protocol
