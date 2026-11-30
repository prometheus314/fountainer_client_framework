// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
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

// Serialisiert value in die kanonische Form (Grundlage des Body-Hashs).
// Wirft std::runtime_error bei NaN/Inf oder nicht unterstuetzten Typen.
std::string canonical_serialize(const nlohmann::json& value);

// Kanonische Textform einer Gleitkommazahl: integrale Werte ohne
// Nachkommateil, sonst kuerzeste Round-Trip-Darstellung. Oeffentlich, damit
// einzeln testbar; wirft std::runtime_error bei NaN/Inf.
std::string canonical_number(double value);
// Escapet nur ", \ und Steuerzeichen < 0x20 (Kurzformen \b \t \n \f \r,
// sonst \u00XX); UTF-8 bleibt unveraendert. Liefert den Inhalt OHNE die
// umschliessenden Anfuehrungszeichen.
std::string escape_json_string(std::string_view s);

}  // namespace fountainer::protocol
