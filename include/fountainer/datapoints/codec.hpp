// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Umsetzung zwischen Wire-JSON und typisierten Datenpunktwerten.
// Der Codec ist die EINZIGE Stelle, die den Wire-Vertrag kennt:
//
//   BOOL              -> JSON true/false          (kein 0/1!)
//   U8/ENUM/I8/...    -> JSON-Number
//   U64               -> 16-stelliger HEX-STRING  (datapoints.c)
//   STR               -> JSON-String, < 64 Bytes
//
// Clientseitige Validierung ist eine Vorpruefung fuer schnelles Feedback —
// autoritativ bleibt immer die Firmware (Konzept §11.7).
#pragma once

#include <cstdint>
#include <string>
#include <variant>

#include <nlohmann/json.hpp>

#include <fountainer/datapoints/datapoint.hpp>
#include <fountainer/result.hpp>

namespace fountainer {

// Dynamischer Wert fuer Tools/GUI/Backend (Konzept §10.5). Die typisierte
// API bleibt der Default-Weg.
using DatapointValue = std::variant<bool, std::uint8_t, std::uint16_t,
                                    std::uint32_t, std::uint64_t, std::int8_t,
                                    std::int16_t, std::int32_t, float,
                                    std::string>;

// Wert als double (bool wird zu 0/1); Strings haben keinen Zahlenwert.
[[nodiscard]] std::optional<double> numeric_of(const DatapointValue& value);

// Welche Variante gehoert laut Deskriptor zu diesem Datenpunkt?
[[nodiscard]] std::size_t value_index_for(DatapointType type) noexcept;

// Wire-JSON -> Wert. Fehler: TypeMismatch (falsche JSON-Art oder unparsbarer
// U64-String), OutOfRange (Zahl passt nicht in den Wire-Typ, z. B. 300 in
// U8). Die Katalog-Grenzen min/max werden hier NICHT geprueft — gelesene
// Werte duerfen ausserhalb liegen (z. B. nach Firmware-Update).
[[nodiscard]] Result<DatapointValue> value_from_json(
    const DatapointDescriptor& descriptor, const nlohmann::json& json);

// Wert -> Wire-JSON. Setzt voraus, dass der Wert zum Deskriptor passt
// (validate() vorher aufrufen).
[[nodiscard]] nlohmann::json value_to_json(const DatapointDescriptor& descriptor,
                                           const DatapointValue& value);

// Typ, Wertebereich und Stringlaenge gegen den Deskriptor pruefen.
[[nodiscard]] Status validate(const DatapointDescriptor& descriptor,
                              const DatapointValue& value);

// Menschenlesbar fuer CLI/Logs (nutzt unit/decimals aus den Annotationen).
[[nodiscard]] std::string to_display_string(const DatapointDescriptor& descriptor,
                                            const DatapointValue& value);

// Typisierten Wert in die Variante heben; prueft, dass der C++-Typ zum
// Wire-Typ des Datenpunkts passt.
template <typename T>
[[nodiscard]] Result<DatapointValue> make_value(const DatapointDescriptor& descriptor,
                                                T value)
{
    DatapointValue boxed{};
    if constexpr (std::is_same_v<T, std::string> ||
                  std::is_convertible_v<T, std::string_view>) {
        boxed = std::string(value);
    } else {
        boxed = value;
    }
    if (boxed.index() != value_index_for(descriptor.type)) {
        return fail(validation_error(
            ErrorCode::TypeMismatch,
            std::string(descriptor.name) + " expects " +
                std::string(to_string(descriptor.type)),
            std::string(descriptor.name)));
    }
    return boxed;
}

// Wert aus der Variante holen — liefert TypeMismatch statt zu werfen.
template <typename T>
[[nodiscard]] Result<T> value_cast(const DatapointValue& value)
{
    if (const T* typed = std::get_if<T>(&value)) return *typed;
    return fail(validation_error(ErrorCode::TypeMismatch,
                                 "datapoint value has a different wire type"));
}

}  // namespace fountainer
