// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Envelope layer — mirror of fountain_proto/envelope.py: envelope and body
// fields at the top JSON level; "auth" is set later by auth::sign().
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace fountainer::protocol {

// Wall-clock time in milliseconds since the epoch (envelope field "ts").
std::int64_t now_ms();

// Throws std::runtime_error on an unknown message type ("v" comes from the
// META table). msg_id/in_reply_to empty = omit the field; ts < 0 = now_ms().
nlohmann::json build_message(std::string_view name,
                             const nlohmann::json& body = nlohmann::json::object(),
                             const std::string& msg_id = "",
                             const std::string& in_reply_to = "",
                             std::int64_t ts = -1);

}  // namespace fountainer::protocol
