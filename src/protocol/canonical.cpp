// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Kanonische JSON-Serialisierung fuer die MAC-Berechnung.
#include "fountainer/protocol/canonical.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace fountainer::protocol {

namespace {

// Vorwaertsdeklaration; die rekursive Definition steht weiter unten.
void serialize_into(const nlohmann::json& value, std::string& out);

}  // namespace

// Escaped den Inhalt eines JSON-Strings (ohne umschliessende
// Anfuehrungszeichen). Muss byte-genau zur Gegenseite passen, sonst
// stimmt der Body-Hash und damit die MAC nicht.
std::string escape_json_string(std::string_view s)
{
    // Minimale Escapes wie Python ensure_ascii=False: nur ", \ und
    // Steuerzeichen < 0x20 (mit den ueblichen Kurzformen). UTF-8 unveraendert.
    std::string out;
    out.reserve(s.size() + 2);
    for (const char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\t': out += "\\t"; break;
        case '\n': out += "\\n"; break;
        case '\f': out += "\\f"; break;
        case '\r': out += "\\r"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x",
                              static_cast<unsigned>(static_cast<unsigned char>(c)));
                out += buf;
            } else {
                out += c;
            }
        }
    }
    return out;
}

// Kanonische Textform einer Gleitkommazahl: ganzzahlige Werte im
// int64-Bereich ohne Nachkommateil, alle anderen in der kuerzesten
// Darstellung, die beim Zuruecklesen exakt denselben double ergibt.
// NaN/Inf sind in JSON nicht darstellbar und fuehren zu einer Exception.
std::string canonical_number(double value)
{
    if (!std::isfinite(value)) {
        throw std::runtime_error("canonical JSON: non-finite number");
    }
    // cJSON-Regel des Geraets: integrale Doubles ohne Nachkommateil.
    // Obergrenze exklusiv: 2^63 selbst passt nicht mehr in int64.
    if (value == std::trunc(value) &&
        value >= -9223372036854775808.0 && value < 9223372036854775808.0) {
        return std::to_string(static_cast<std::int64_t>(value));
    }
    // Kuerzeste Round-Trip-Darstellung wie Python repr: 15, 16, dann 17
    // signifikante Stellen probieren, bis strtod den Wert exakt liefert.
    char buf[32];
    for (int precision = 15; precision <= 17; precision++) {
        std::snprintf(buf, sizeof buf, "%.*g", precision, value);
        if (std::strtod(buf, nullptr) == value) {
            break;
        }
    }
    // snprintf folgt der C-Locale der Anwendung: ein Dezimalkomma (de_DE)
    // wuerde Body-Hash und MAC verfaelschen.
    std::string text(buf);
    std::replace(text.begin(), text.end(), ',', '.');
    return text;
}

namespace {

// Haengt die kanonische Form von value an out an und steigt rekursiv in
// Arrays und Objekte ab: keine Leerzeichen, Objekt-Keys sortiert, Zahlen
// nach canonical_number(). Binaer- und verworfene Werte werfen.
void serialize_into(const nlohmann::json& value, std::string& out)
{
    using nlohmann::json;
    switch (value.type()) {
    case json::value_t::null:
        out += "null";
        break;
    case json::value_t::boolean:
        out += value.get<bool>() ? "true" : "false";
        break;
    case json::value_t::number_integer:
        out += std::to_string(value.get<std::int64_t>());
        break;
    case json::value_t::number_unsigned:
        out += std::to_string(value.get<std::uint64_t>());
        break;
    case json::value_t::number_float:
        out += canonical_number(value.get<double>());
        break;
    case json::value_t::string:
        out += '"';
        out += escape_json_string(value.get_ref<const std::string&>());
        out += '"';
        break;
    case json::value_t::array: {
        out += '[';
        bool first = true;
        for (const auto& element : value) {
            if (!first) {
                out += ',';
            }
            first = false;
            serialize_into(element, out);
        }
        out += ']';
        break;
    }
    case json::value_t::object: {
        // nlohmann::json (std::map) iteriert Keys lexikographisch — das IST
        // die sort_keys-Ordnung (byteweise UTF-8 == Codepoint-Ordnung).
        out += '{';
        bool first = true;
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (!first) {
                out += ',';
            }
            first = false;
            out += '"';
            out += escape_json_string(it.key());
            out += "\":";
            serialize_into(it.value(), out);
        }
        out += '}';
        break;
    }
    default:
        throw std::runtime_error("canonical JSON: unsupported value type");
    }
}

}  // namespace

// Oeffentlicher Einstieg: serialisiert einen beliebigen JSON-Wert in die
// kanonische Zeichenkette, ueber die der Body-Hash gebildet wird.
std::string canonical_serialize(const nlohmann::json& value)
{
    std::string out;
    serialize_into(value, out);
    return out;
}

}  // namespace fountainer::protocol
