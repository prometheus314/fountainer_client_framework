// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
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

// Inhalt des ota_check des Geraets: laufende Firmware und Hardware-Revision
// (fehlende Felder bleiben leer).
struct OtaCheck {
    std::string current_version;
    std::string hw_rev;
};

// Entscheidung "kein Update" — wird als ota_none beantwortet.
struct NoUpdate {};

// Entscheidung "Update anbieten" — die Felder gehen unveraendert in die
// signierte ota_available-Nachricht.
struct OtaAvailable {
    std::string version;
    std::string url;
    std::string sha256;
    std::uint64_t size = 0;
};

// Ergebnis einer OtaPolicy: genau eine der beiden Antworten.
using OtaDecision = std::variant<NoUpdate, OtaAvailable>;

// Erweiterungspunkt: entscheidet pro Verbindung, wie der ota_check
// beantwortet wird. Die Session ruft check() hoechstens einmal pro
// Verbindung (beim verifizierten ota_check im Handshake) auf ihrem Thread
// (Client: IO-Thread) — nicht blockieren.
class OtaPolicy {
public:
    // Virtuell, damit Policies ueber den Basiszeiger zerstoert werden.
    virtual ~OtaPolicy() = default;
    // device: Identitaet aus dem hello; request: Angaben aus dem ota_check.
    virtual OtaDecision check(const ConnectionInfo& device, const OtaCheck& request) = 0;
};

// Default fuer lokale Wartungsverbindungen.
class NoUpdatePolicy final : public OtaPolicy {
public:
    // Antwortet unabhaengig von Geraet und Version immer mit "kein Update".
    OtaDecision check(const ConnectionInfo&, const OtaCheck&) override
    {
        return NoUpdate{};
    }
};

// Liefert eine frische NoUpdatePolicy; die Session setzt sie ein, wenn keine
// Policy konfiguriert ist.
inline std::shared_ptr<OtaPolicy> no_update_policy()
{
    return std::make_shared<NoUpdatePolicy>();
}

}  // namespace fountainer::protocol
