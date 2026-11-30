// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Datapoint codec: wire JSON <-> typed values, range check, display.
#include "fountainer/datapoints/codec.hpp"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace fountainer {
namespace {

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

// 16 upper-case hex digits — identical to the firmware.
std::string u64_hex(std::uint64_t value)
{
    char buffer[17];
    std::snprintf(buffer, sizeof buffer, "%016llX",
                  static_cast<unsigned long long>(value));
    return buffer;
}

// On write the firmware additionally accepts decimal (strtoull with
// base 0); here the value is always read as hex, and the whole string
// must be consumed.
Result<std::uint64_t> parse_u64(const DatapointDescriptor& descriptor,
                                const std::string& text)
{
    // strtoull itself would accept leading whitespace and a sign
    // ("-1" would yield 0xFFFF...): the first char must be a hex digit.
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

// No silent truncation (a 300 in a U8 is an error, not a 44);
// fractional values are rounded to the nearest integer.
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

// The numbers must match the order of the variant alternatives in
// codec.hpp.
std::size_t value_index_for(DatapointType type) noexcept
{
    switch (type) {
    case DatapointType::Bool: return 0;
    case DatapointType::U8:   return 1;
    case DatapointType::Enum: return 1;   // ENUM is a U8 on the wire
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

Result<DatapointValue> value_from_json(const DatapointDescriptor& descriptor,
                                       const nlohmann::json& json)
{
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

    // All remaining types arrive as Number; read via double because
    // double represents every 32-bit integer value exactly.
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
        // Outside the float range the conversion would be undefined.
        if (std::abs(number) > static_cast<double>(std::numeric_limits<float>::max())) {
            return fail(out_of_range(descriptor, "value exceeds the float range"));
        }
        return DatapointValue{static_cast<float>(number)};
    default:                  return fail(type_mismatch(descriptor, "unsupported type"));
    }
}

// Only U64 needs the descriptor (hex string); if the value there does not
// match the type, std::get throws bad_variant_access.
nlohmann::json value_to_json(const DatapointDescriptor& descriptor,
                             const DatapointValue& value)
{
    if (descriptor.type == DatapointType::U64) {
        return nlohmann::json(u64_hex(std::get<std::uint64_t>(value)));
    }
    return std::visit(
        [](const auto& typed) -> nlohmann::json {
            using T = std::decay_t<decltype(typed)>;
            if constexpr (std::is_same_v<T, std::uint8_t> ||
                          std::is_same_v<T, std::int8_t>) {
                // otherwise nlohmann would turn it into a character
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
        [](const auto& typed) -> std::optional<double> {
            using T = std::decay_t<decltype(typed)>;
            if constexpr (std::is_same_v<T, std::string>) return std::nullopt;
            else return static_cast<double>(typed);
        },
        value);
}

Status validate(const DatapointDescriptor& descriptor, const DatapointValue& value)
{
    if (value.index() != value_index_for(descriptor.type)) {
        return fail(type_mismatch(
            descriptor, "value type does not match " +
                            std::string(to_string(descriptor.type))));
    }

    if (const auto* text = std::get_if<std::string>(&value)) {
        if (text->size() > kDatapointStringMax) {
            return fail(value_error(
                ErrorCode::ValueTooLong, descriptor,
                std::to_string(text->size()) + " bytes exceed the device limit of " +
                    std::to_string(kDatapointStringMax)));
        }
        return ok();
    }

    if (!descriptor.numeric()) return ok();   // BOOL/U64: no limits

    // Strings are already handled above, here there is always a number.
    const double number = numeric_of(value).value_or(0.0);

    // NaN passes every magnitude comparison, infinity every open bound.
    if (!std::isfinite(number)) {
        return fail(out_of_range(descriptor, "value is not a finite number"));
    }

    // The firmware holds min/max as FLOAT (dp_desc_t) — the client must
    // compare in the same precision, otherwise it rejects valid limit
    // values (float(0.01) < double(0.01), found live on the device).
    const double min_bound = static_cast<double>(static_cast<float>(descriptor.min));
    const double max_bound = static_cast<double>(static_cast<float>(descriptor.max));

    // NaN as a bound means "unbounded".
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

// Formats according to the value's actual alternative, not according to
// descriptor.type.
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
        // Remaining integer types; via (unsigned) long long so that
        // 8-bit values appear as a number and not as a character.
        out = std::visit(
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
