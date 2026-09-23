// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Kanonische JSON-Serialisierung fuer die MAC-Berechnung — byte-gleich zu
// Python json.dumps(body, sort_keys=True, separators=(",",":"),
// ensure_ascii=False) UND zum cJSON-Re-Print des Geraets:
//   - Objekt-Keys lexikographisch sortiert (nlohmann::json nutzt std::map,
//     iteriert also bereits sortiert — NIEMALS auf ordered_json umstellen!)
//   - kompakte Separatoren, UTF-8 unveraendert
//   - integrale Floats als Ganzzahl ("10" statt "10.0" — cJSON-Regel)
//   - sonst kuerzeste Round-Trip-Darstellung (Probe 15->17 signifikante
//     Stellen, wie Python repr)
#pragma once

#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace fountainer::protocol {

std::string canonical_serialize(const nlohmann::json& value);

// Einzeln testbar:
std::string canonical_number(double value);
std::string escape_json_string(std::string_view s);

}  // namespace fountainer::protocol
