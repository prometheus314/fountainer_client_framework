// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Datenpunkt-Codec: Wire-JSON <-> typisierte Werte, Bereichspruefung, Anzeige.
#include "fountainer/datapoints/codec.hpp"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace fountainer {
namespace {

// Validierungsfehler mit dem Datenpunktnamen als Praefix der Meldung und im
// datapoint-Feld.
Error value_error(ErrorCode code, const DatapointDescriptor& descriptor,
                  std::string detail)
{
    return validation_error(code,
                            std::string(descriptor.name) + ": " + std::move(detail),
                            std::string(descriptor.name));
}

Error type_mismatch(const DatapointDescriptor& descriptor, std::string detail)
{
    return value_error(ErrorCode::TypeMismatch, descriptor, std::move(detail));
}

Error out_of_range(const DatapointDescriptor& descriptor, std::string detail)
{
    return value_error(ErrorCode::OutOfRange, descriptor, std::move(detail));
}

// U64 in der Wire-Darstellung: 16 Hex-Stellen in Grossbuchstaben —
// identisch zur Firmware.
std::string u64_hex(std::uint64_t value)
{
    char buffer[17];
    std::snprintf(buffer, sizeof buffer, "%016llX",
                  static_cast<unsigned long long>(value));
    return buffer;
}

// U64 kommt als 16-stelliger Hex-String ("0000000000000F01") herein; die
// Firmware akzeptiert beim Schreiben zusaetzlich Dezimal (strtoull mit
// base 0).
// Hier wird immer als Hex (Basis 16) gelesen; der ganze String muss
// verbraucht sein. Fehler (leer, Restzeichen, Ueberlauf) -> TypeMismatch.
Result<std::uint64_t> parse_u64(const DatapointDescriptor& descriptor,
                                const std::string& text)
{
    // strtoull selbst naehme fuehrende Leerzeichen und ein Vorzeichen an
    // ("-1" ergaebe 0xFFFF...): das erste Zeichen muss eine Hex-Ziffer sein.
    if (text.empty() || std::isxdigit(static_cast<unsigned char>(text.front())) == 0) {
        return fail(type_mismatch(descriptor, "not a 64-bit hex value: '" + text + "'"));
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text.c_str(), &end, 16);
    if (end == text.c_str() || (end != nullptr && *end != '\0') || errno == ERANGE) {
        return fail(type_mismatch(descriptor, "not a 64-bit hex value: '" + text + "'"));
    }
    return static_cast<std::uint64_t>(parsed);
}

// Ganzzahlige Wire-Typen: JSON-Number -> exakter C++-Typ, ohne stilles
// Abschneiden (ein 300 in einem U8 ist ein Fehler, kein 44).
// Nicht endliche Werte -> TypeMismatch, ausserhalb des Typbereichs ->
// OutOfRange. Nachkommastellen werden auf die naechste Ganzzahl gerundet.
template <typename T>
Result<DatapointValue> narrow(const DatapointDescriptor& descriptor, double number)
{
    if (!std::isfinite(number)) {
        return fail(type_mismatch(descriptor, "value is not finite"));
    }
    const double rounded = std::nearbyint(number);
    if (rounded < static_cast<double>(std::numeric_limits<T>::lowest()) ||
        rounded > static_cast<double>(std::numeric_limits<T>::max())) {
        return fail(out_of_range(
            descriptor, std::to_string(number) + " does not fit into " +
                            std::string(to_string(descriptor.type))));
    }
    return DatapointValue{static_cast<T>(rounded)};
}

}  // namespace

// Index der passenden Alternative in DatapointValue. Die Zahlen muessen
// zur Reihenfolge der variant-Alternativen in codec.hpp passen. Ein Wert
// ausserhalb des Enums faellt auf 9 (String) zurueck.
std::size_t value_index_for(DatapointType type) noexcept
{
    switch (type) {
    case DatapointType::Bool: return 0;
    case DatapointType::U8:   return 1;
    case DatapointType::Enum: return 1;   // ENUM ist auf dem Draht ein U8
    case DatapointType::U16:  return 2;
    case DatapointType::U32:  return 3;
    case DatapointType::U64:  return 4;
    case DatapointType::I8:   return 5;
    case DatapointType::I16:  return 6;
    case DatapointType::I32:  return 7;
    case DatapointType::F32:  return 8;
    case DatapointType::Str:  return 9;
    }
    return 9;
}

// Strikte Typpruefung je Wire-Typ; Ganzzahlen muessen exakt in den
// Zieltyp passen (keine stille Kuerzung).
Result<DatapointValue> value_from_json(const DatapointDescriptor& descriptor,
                                       const nlohmann::json& json)
{
    // Zuerst die Typen, die keine JSON-Number sind.
    switch (descriptor.type) {
    case DatapointType::Bool:
        if (!json.is_boolean()) return fail(type_mismatch(descriptor, "expected bool"));
        return DatapointValue{json.get<bool>()};

    case DatapointType::Str:
        if (!json.is_string()) return fail(type_mismatch(descriptor, "expected string"));
        return DatapointValue{json.get<std::string>()};

    case DatapointType::U64: {
        if (!json.is_string()) {
            return fail(type_mismatch(descriptor, "expected hex string (U64)"));
        }
        auto parsed = parse_u64(descriptor, json.get<std::string>());
        if (!parsed) return fail(parsed.error());
        return DatapointValue{*parsed};
    }

    default:
        break;
    }

    // Alle uebrigen Typen kommen als Number; ueber double gelesen, weil
    // double jeden 32-Bit-Ganzzahlwert exakt darstellt.
    if (!json.is_number()) return fail(type_mismatch(descriptor, "expected number"));
    const double number = json.get<double>();

    switch (descriptor.type) {
    case DatapointType::U8:
    case DatapointType::Enum: return narrow<std::uint8_t>(descriptor, number);
    case DatapointType::U16:  return narrow<std::uint16_t>(descriptor, number);
    case DatapointType::U32:  return narrow<std::uint32_t>(descriptor, number);
    case DatapointType::I8:   return narrow<std::int8_t>(descriptor, number);
    case DatapointType::I16:  return narrow<std::int16_t>(descriptor, number);
    case DatapointType::I32:  return narrow<std::int32_t>(descriptor, number);
    case DatapointType::F32:
        // Ausserhalb des float-Bereichs waere die Wandlung undefiniert.
        if (std::abs(number) > static_cast<double>(std::numeric_limits<float>::max())) {
            return fail(out_of_range(descriptor, "value exceeds the float range"));
        }
        return DatapointValue{static_cast<float>(number)};
    default:                  return fail(type_mismatch(descriptor, "unsupported type"));
    }
}

// Kodiert den Wert fuers Wire-JSON. Nur U64 braucht den Deskriptor
// (Hex-String); passt der Wert dort nicht zum Typ, wirft std::get
// bad_variant_access. Alle anderen Alternativen gehen direkt nach JSON.
nlohmann::json value_to_json(const DatapointDescriptor& descriptor,
                             const DatapointValue& value)
{
    if (descriptor.type == DatapointType::U64) {
        return nlohmann::json(u64_hex(std::get<std::uint64_t>(value)));
    }
    return std::visit(
        // Je Alternative nach JSON; 8-Bit-Typen ausdruecklich als Zahl.
        [](const auto& typed) -> nlohmann::json {
            using T = std::decay_t<decltype(typed)>;
            if constexpr (std::is_same_v<T, std::uint8_t> ||
                          std::is_same_v<T, std::int8_t>) {
                // sonst wuerde nlohmann daraus einen Character machen
                return nlohmann::json(static_cast<int>(typed));
            } else {
                return nlohmann::json(typed);
            }
        },
        value);
}

std::optional<double> numeric_of(const DatapointValue& value)
{
    return std::visit(
        // Je Alternative: String -> nullopt, alles andere -> double.
        [](const auto& typed) -> std::optional<double> {
            using T = std::decay_t<decltype(typed)>;
            if constexpr (std::is_same_v<T, std::string>) return std::nullopt;
            else return static_cast<double>(typed);
        },
        value);
}

// Typ, min/max (Vergleich in float-Praezision wie die Firmware) und
// Stringlaenge pruefen; erster Verstoss gewinnt.
Status validate(const DatapointDescriptor& descriptor, const DatapointValue& value)
{
    if (value.index() != value_index_for(descriptor.type)) {
        return fail(type_mismatch(
            descriptor, "value type does not match " +
                            std::string(to_string(descriptor.type))));
    }

    // Strings: nur die Laenge in Bytes zaehlt.
    if (const auto* text = std::get_if<std::string>(&value)) {
        if (text->size() > kDatapointStringMax) {
            return fail(value_error(
                ErrorCode::ValueTooLong, descriptor,
                std::to_string(text->size()) + " bytes exceed the device limit of " +
                    std::to_string(kDatapointStringMax)));
        }
        return ok();
    }

    if (!descriptor.numeric()) return ok();   // BOOL/U64: keine Grenzen

    // Strings sind oben bereits abgehandelt, hier gibt es immer eine Zahl.
    const double number = numeric_of(value).value_or(0.0);

    // NaN besteht jeden Groessenvergleich, Unendlich jede offene Grenze.
    if (!std::isfinite(number)) {
        return fail(out_of_range(descriptor, "value is not a finite number"));
    }

    // Die Firmware haelt min/max als FLOAT (dp_desc_t) — der Client muss in
    // derselben Praezision vergleichen, sonst lehnt er gueltige Grenzwerte
    // ab (float(0.01) < double(0.01), live am Geraet gefunden).
    const double min_bound = static_cast<double>(static_cast<float>(descriptor.min));
    const double max_bound = static_cast<double>(static_cast<float>(descriptor.max));

    // NaN als Grenze bedeutet "unbeschraenkt".
    if (!std::isnan(min_bound) && number < min_bound) {
        return fail(out_of_range(descriptor, std::to_string(number) + " < min " +
                                                 std::to_string(descriptor.min)));
    }
    if (!std::isnan(max_bound) && number > max_bound) {
        return fail(out_of_range(descriptor, std::to_string(number) + " > max " +
                                                 std::to_string(descriptor.max)));
    }
    return ok();
}

// Formatiert nach der tatsaechlichen Alternative des Werts (nicht nach
// descriptor.type): bool als true/false, U64 wie auf dem Draht als
// 16-stelliges Hex, float mit den empfohlenen Nachkommastellen (sonst 3),
// Ganzzahlen dezimal. Eine Einheit wird mit Leerzeichen angehaengt.
std::string to_display_string(const DatapointDescriptor& descriptor,
                              const DatapointValue& value)
{
    std::string out;
    if (const auto* flag = std::get_if<bool>(&value)) {
        out = *flag ? "true" : "false";
    } else if (const auto* text = std::get_if<std::string>(&value)) {
        out = *text;
    } else if (const auto* wide = std::get_if<std::uint64_t>(&value)) {
        out = u64_hex(*wide);
    } else if (const auto* real = std::get_if<float>(&value)) {
        char buffer[32];
        const int decimals = descriptor.metadata.decimals >= 0
                                 ? descriptor.metadata.decimals
                                 : 3;
        std::snprintf(buffer, sizeof buffer, "%.*f", decimals,
                      static_cast<double>(*real));
        out = buffer;
    } else {
        // Restliche Ganzzahltypen; ueber (unsigned) long long, damit
        // 8-Bit-Werte als Zahl und nicht als Zeichen erscheinen.
        out = std::visit(
            // Je Alternative als Dezimalzahl (String-Zweig unerreichbar).
            [](const auto& typed) -> std::string {
                using T = std::decay_t<decltype(typed)>;
                if constexpr (std::is_same_v<T, std::string>) {
                    return typed;
                } else if constexpr (std::is_signed_v<T>) {
                    return std::to_string(static_cast<long long>(typed));
                } else {
                    return std::to_string(static_cast<unsigned long long>(typed));
                }
            },
            value);
    }

    if (!descriptor.metadata.unit.empty()) {
        out += ' ';
        out.append(descriptor.metadata.unit);
    }
    return out;
}

}  // namespace fountainer
