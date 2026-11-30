// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Adressierung des Geraets. Bewusst ein reiner Wertetyp — Endpunktwahl ist
// Anwendungssache, das Framework leitet daraus nichts Sicherheitsrelevantes
// mehr ab (siehe EndpointIdentityPolicy in security.hpp).
#pragma once

#include <cstdint>
#include <string>

namespace fountainer {

// Lokaler Wartungszugang der Firmware: wss://<ip>:4443/ws, Subprotocol
// "fountain", mTLS zwingend (local_server.h).
inline constexpr std::uint16_t kDefaultLocalPort = 4443;
inline constexpr const char* kDefaultPath = "/ws";
inline constexpr const char* kSubprotocol = "fountain";

// Zieladresse einer WSS-Verbindung; die Defaults passen zum lokalen
// Wartungszugang, es fehlt nur der host.
struct Endpoint {
    std::string host;                        // IP-Literal ODER Domainname
    std::uint16_t port = kDefaultLocalPort;
    std::string path = kDefaultPath;
    std::string subprotocol = kSubprotocol;

    // URL-Form fuer Logs/Fehlermeldungen: "wss://<host>:<port><path>".
    [[nodiscard]] std::string to_string() const
    {
        return "wss://" + host + ":" + std::to_string(port) + path;
    }
};

}  // namespace fountainer
