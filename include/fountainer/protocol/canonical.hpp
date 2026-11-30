// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Canonical JSON serialization for the MAC computation — byte-identical to
// Python json.dumps(sort_keys=True, separators=(",",":"), ensure_ascii=False)
// and to the device's cJSON re-print: keys sorted (nlohmann::json uses
// std::map — NEVER switch to ordered_json!), integral floats as integers
// ("10" instead of "10.0"), otherwise shortest round-trip representation.
#pragma once

#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace fountainer::protocol {

// Throws std::runtime_error on NaN/Inf or unsupported types.
std::string canonical_serialize(const nlohmann::json& value);

// Public for separate testing; throws std::runtime_error on NaN/Inf.
std::string canonical_number(double value);
// Escapes only ", \ and control characters < 0x20 (short forms \b \t \n \f \r,
// otherwise \u00XX); UTF-8 stays unchanged. Returns the content WITHOUT the
// enclosing quotes.
std::string escape_json_string(std::string_view s);

}  // namespace fountainer::protocol
