// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Envelope-Schicht — Spiegel von fountain_proto/envelope.py: verpackt einen
// Body in eine vollstaendige Wire-Nachricht (Envelope-Felder + Body-Felder
// auf der obersten JSON-Ebene; "auth" setzt spaeter auth::sign()).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace fountainer::protocol {

// Wanduhrzeit in Millisekunden seit Epoch (Envelope-Feld "ts").
std::int64_t now_ms();

// Wirft std::runtime_error bei unbekanntem Nachrichtentyp ("v" kommt aus der
// META-Tabelle). msg_id/in_reply_to leer = Feld weglassen; ts < 0 = now_ms().
nlohmann::json build_message(std::string_view name,
                             const nlohmann::json& body = nlohmann::json::object(),
                             const std::string& msg_id = "",
                             const std::string& in_reply_to = "",
                             std::int64_t ts = -1);

}  // namespace fountainer::protocol
