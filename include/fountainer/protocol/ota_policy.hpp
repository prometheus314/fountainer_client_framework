// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// OTA-Entscheidung im Handshake (Konzept §17). Das Geraet sendet nach
// hello_ack einen signierten ota_check — der Controller MUSS antworten,
// sonst laeuft die Session nie an.
//
// Lokal ist die Antwort immer ota_none: local_protocol.c setzt on_ota
// bewusst auf NULL, ein lokal gesendetes ota_available wuerde also gar
// keinen OTA-Job starten. Ein echter OTA-Workflow gehoert ins Backend.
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

struct OtaAvailable {
    std::string version;
    std::string url;
    std::string sha256;
    std::uint64_t size = 0;
};

using OtaDecision = std::variant<NoUpdate, OtaAvailable>;

class OtaPolicy {
public:
    virtual ~OtaPolicy() = default;
    virtual OtaDecision check(const ConnectionInfo& device, const OtaCheck& request) = 0;
};

// Default fuer lokale Wartungsverbindungen.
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
