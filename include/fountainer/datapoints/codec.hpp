// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Conversion between wire JSON and typed datapoint values — the ONLY place
// that knows the wire contract: BOOL -> true/false (no 0/1!), numeric
// types/ENUM -> Number, U64 -> 16-digit HEX STRING (datapoints.c),
// STR -> String < 64 bytes. Validation is only a pre-check; the firmware
// remains authoritative (concept §11.7).
#pragma once

#include <cstdint>
#include <string>
#include <variant>

#include <nlohmann/json.hpp>

#include <fountainer/datapoints/datapoint.hpp>
#include <fountainer/result.hpp>

namespace fountainer {

// Dynamic value for tools/GUI/backend (concept §10.5).
using DatapointValue = std::variant<bool, std::uint8_t, std::uint16_t,
                                    std::uint32_t, std::uint64_t, std::int8_t,
                                    std::int16_t, std::int32_t, float,
                                    std::string>;

// bool becomes 0/1; strings have no numeric value.
[[nodiscard]] std::optional<double> numeric_of(const DatapointValue& value);

// Variant index for the wire type.
[[nodiscard]] std::size_t value_index_for(DatapointType type) noexcept;

// Errors: TypeMismatch (wrong JSON kind, unparsable U64 string), OutOfRange
// (does not fit the wire type). Catalog limits min/max are NOT checked
// here — values read may lie outside them.
[[nodiscard]] Result<DatapointValue> value_from_json(
    const DatapointDescriptor& descriptor, const nlohmann::json& json);

// Assumes the value matches the descriptor (validate() first).
[[nodiscard]] nlohmann::json value_to_json(const DatapointDescriptor& descriptor,
                                           const DatapointValue& value);

// Checks type, value range and string length against the descriptor.
[[nodiscard]] Status validate(const DatapointDescriptor& descriptor,
                              const DatapointValue& value);

// Uses unit/decimals from the annotations.
[[nodiscard]] std::string to_display_string(const DatapointDescriptor& descriptor,
                                            const DatapointValue& value);

// TypeMismatch if the C++ type does not match the datapoint's wire type.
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

// Returns TypeMismatch instead of throwing.
template <typename T>
[[nodiscard]] Result<T> value_cast(const DatapointValue& value)
{
    if (const T* typed = std::get_if<T>(&value)) return *typed;
    return fail(validation_error(ErrorCode::TypeMismatch,
                                 "datapoint value has a different wire type"));
}

}  // namespace fountainer
