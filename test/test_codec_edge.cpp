// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Codec edge cases: integer limits per wire type, NaN/Inf, rounding, U64 hex,
// display strings, make_value/value_cast, string lengths.
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

#include <fountainer/datapoints/catalog.hpp>
#include <fountainer/datapoints/codec.hpp>

using namespace fountainer;
using nlohmann::json;

namespace {

// First catalog entry with the wire type, or nullptr.
const DatapointDescriptor* find_of(DatapointType type)
{
    for (const auto& d : catalog::all()) if (d.type == type) return &d;
    return nullptr;
}

// Like find_of, but throws if the type is missing from the catalog.
const DatapointDescriptor& first_of(DatapointType type)
{
    const auto* d = find_of(type);
    if (d == nullptr) throw std::runtime_error("no datapoint of that type in the catalog");
    return *d;
}

// True if `j` decodes without error to exactly the C++ type T with value `expected`.
template <typename T>
bool decodes_to(const DatapointDescriptor& d, const json& j, T expected)
{
    auto v = value_from_json(d, j);
    return v && std::holds_alternative<T>(*v) && std::get<T>(*v) == expected;
}

}  // namespace

TEST_CASE("integer wire types reject values outside their exact range")
{
    const auto& u8 = first_of(DatapointType::U8);
    CHECK(decodes_to<std::uint8_t>(u8, 255, 255));
    CHECK_FALSE(value_from_json(u8, 256));
    CHECK_FALSE(value_from_json(u8, -1));
    CHECK(value_from_json(u8, 256).error().code == ErrorCode::OutOfRange);

    // ENUM shares wire form and C++ type with U8.
    CHECK(decodes_to<std::uint8_t>(catalog::at(dp::Fon_Current_State), 3, 3));

    const auto& u16 = first_of(DatapointType::U16);
    CHECK(decodes_to<std::uint16_t>(u16, 65535, 65535));
    CHECK_FALSE(value_from_json(u16, 65536));

    const auto& u32 = first_of(DatapointType::U32);
    CHECK(decodes_to<std::uint32_t>(u32, 4294967295.0, 4294967295u));
    CHECK_FALSE(value_from_json(u32, 4294967296.0));

    const auto& i8 = first_of(DatapointType::I8);
    CHECK(decodes_to<std::int8_t>(i8, -128, -128));
    CHECK(decodes_to<std::int8_t>(i8, 127, 127));
    CHECK_FALSE(value_from_json(i8, -129));
    CHECK_FALSE(value_from_json(i8, 128));

    const auto& i16 = first_of(DatapointType::I16);
    CHECK(decodes_to<std::int16_t>(i16, -32768, -32768));
    CHECK_FALSE(value_from_json(i16, 32768));

    // I32 currently has no catalog entry; the codec path exists nonetheless.
    if (const auto* i32 = find_of(DatapointType::I32)) {
        CHECK(decodes_to<std::int32_t>(*i32, -2147483648.0, std::numeric_limits<std::int32_t>::min()));
        CHECK(decodes_to<std::int32_t>(*i32, 2147483647.0, std::numeric_limits<std::int32_t>::max()));
        CHECK_FALSE(value_from_json(*i32, 2147483648.0));
    }
}

// The range check applies AFTER rounding (255.6 -> 256 is invalid for U8).
TEST_CASE("integers round to nearest, never truncate; non-finite is a type error")
{
    const auto& u8 = first_of(DatapointType::U8);
    CHECK(decodes_to<std::uint8_t>(u8, 7.4, 7));
    CHECK(decodes_to<std::uint8_t>(u8, 7.6, 8));
    CHECK(decodes_to<std::uint8_t>(u8, 255.4, 255));
    CHECK_FALSE(value_from_json(u8, 255.6));   // rounds to 256

    CHECK(value_from_json(u8, std::numeric_limits<double>::quiet_NaN()).error().code == ErrorCode::TypeMismatch);
    CHECK(value_from_json(u8, std::numeric_limits<double>::infinity()).error().code == ErrorCode::TypeMismatch);
    CHECK(value_from_json(u8, "7").error().code == ErrorCode::TypeMismatch);
    CHECK(value_from_json(u8, true).error().code == ErrorCode::TypeMismatch);
    CHECK(value_from_json(u8, json::object()).error().code == ErrorCode::TypeMismatch);
}

TEST_CASE("F32 accepts integers and decimals, Bool only booleans, Str only strings")
{
    const auto& f32 = catalog::at(dp::Fon_Min_Pressure);
    CHECK(decodes_to<float>(f32, 2, 2.0f));
    CHECK(decodes_to<float>(f32, 2.5, 2.5f));
    CHECK_FALSE(value_from_json(f32, "2.5"));
    CHECK_FALSE(value_from_json(f32, nullptr));

    const auto& flag = catalog::at(dp::Fon_Pressure_Manual);
    CHECK(decodes_to<bool>(flag, true, true));
    CHECK_FALSE(value_from_json(flag, 1));
    CHECK_FALSE(value_from_json(flag, "true"));

    const auto& text = catalog::at(dp::Network_SSID);
    CHECK(decodes_to<std::string>(text, "lab", std::string("lab")));
    CHECK_FALSE(value_from_json(text, 42));
    // Reading checks NO length (newer firmware may deliver longer strings).
    CHECK(value_from_json(text, std::string(200, 'x')));
}

TEST_CASE("U64 hex parsing: case-insensitive, no decimal, no garbage, no empty")
{
    const auto& serial = catalog::at(dp::Device_Serial_Number);
    CHECK(decodes_to<std::uint64_t>(serial, "00000000000000ff", 255u));
    CHECK(decodes_to<std::uint64_t>(serial, "FFFFFFFFFFFFFFFF", std::numeric_limits<std::uint64_t>::max()));
    CHECK(decodes_to<std::uint64_t>(serial, "0x10", 16u));   // strtoull base 16 accepts the prefix
    CHECK_FALSE(value_from_json(serial, ""));
    CHECK_FALSE(value_from_json(serial, "12 34"));
    CHECK_FALSE(value_from_json(serial, "xyz"));
    CHECK_FALSE(value_from_json(serial, 255));
    CHECK_FALSE(value_from_json(serial, "1FFFFFFFFFFFFFFFF"));   // 17 digits: ERANGE

    // The way back is always 16 uppercase characters.
    CHECK(value_to_json(serial, DatapointValue{std::uint64_t{255}}) == json("00000000000000FF"));
    CHECK(value_to_json(serial, DatapointValue{std::uint64_t{0}}) == json("0000000000000000"));
}

// uint8_t/int8_t are char-like and must not show up as characters.
TEST_CASE("value_to_json emits numbers for 8-bit types, not characters")
{
    const auto& u8 = first_of(DatapointType::U8);
    CHECK(value_to_json(u8, DatapointValue{std::uint8_t{65}}) == json(65));
    const auto& i8 = first_of(DatapointType::I8);
    CHECK(value_to_json(i8, DatapointValue{std::int8_t{-3}}) == json(-3));
    const auto& flag = catalog::at(dp::Fon_Pressure_Manual);
    CHECK(value_to_json(flag, DatapointValue{true}) == json(true));
    const auto& f32 = catalog::at(dp::Fon_Min_Pressure);
    CHECK(value_to_json(f32, DatapointValue{2.5f}) == json(2.5));
}

TEST_CASE("validate compares bounds in float precision and honours unbounded NaN")
{
    const auto& min_pressure = catalog::at(dp::Fon_Min_Pressure);   // 0..10
    CHECK(validate(min_pressure, DatapointValue{0.0f}));
    CHECK(validate(min_pressure, DatapointValue{10.0f}));
    CHECK(validate(min_pressure, DatapointValue{0.01f}));   // float(0.01) vs double(0.01)
    CHECK(validate(min_pressure, DatapointValue{-0.0f}));
    auto below = validate(min_pressure, DatapointValue{-0.001f});
    REQUIRE_FALSE(below.has_value());
    CHECK(below.error().code == ErrorCode::OutOfRange);
    CHECK(below.error().datapoint == "Fon_Min_Pressure");
    CHECK_FALSE(validate(min_pressure, DatapointValue{10.001f}));

    // Type error before range error.
    CHECK(validate(min_pressure, DatapointValue{std::uint16_t{1}}).error().code == ErrorCode::TypeMismatch);

    // Unbounded datapoints (NaN limits) take anything.
    const auto& pressure = catalog::at(dp::Fon_Current_Pressure);
    REQUIRE(std::isnan(pressure.min));
    CHECK(validate(pressure, DatapointValue{-1000.0f}));
    CHECK(validate(pressure, DatapointValue{1e30f}));

    // Bool and U64: no limits, but a type.
    CHECK(validate(catalog::at(dp::Fon_Pressure_Manual), DatapointValue{false}));
    CHECK_FALSE(validate(catalog::at(dp::Fon_Pressure_Manual), DatapointValue{std::uint8_t{1}}));
    CHECK(validate(catalog::at(dp::Device_Serial_Number), DatapointValue{std::uint64_t{~0ULL}}));
}

TEST_CASE("string length limit is exactly 63 bytes (UTF-8 bytes, not characters)")
{
    const auto& ssid = catalog::at(dp::Network_SSID);
    CHECK(validate(ssid, DatapointValue{std::string(63, 'a')}));
    CHECK_FALSE(validate(ssid, DatapointValue{std::string(64, 'a')}));
    CHECK(validate(ssid, DatapointValue{std::string()}));
    // 32 umlauts = 64 bytes -> too long.
    std::string umlauts;
    for (int i = 0; i < 32; i++) umlauts += "\xc3\xa4";
    CHECK(umlauts.size() == 64);
    CHECK(validate(ssid, DatapointValue{umlauts}).error().code == ErrorCode::ValueTooLong);
}

TEST_CASE("make_value and value_cast guard the C++ type against the wire type")
{
    const auto& f32 = catalog::at(dp::Fon_Min_Pressure);
    CHECK(make_value(f32, 2.5f));
    auto wrong = make_value(f32, std::uint8_t{2});
    REQUIRE_FALSE(wrong.has_value());
    CHECK(wrong.error().code == ErrorCode::TypeMismatch);
    CHECK(wrong.error().message.find("F32") != std::string::npos);

    const auto& text = catalog::at(dp::Network_SSID);
    auto from_literal = make_value(text, "lab");
    REQUIRE(from_literal.has_value());
    CHECK(std::get<std::string>(*from_literal) == "lab");
    CHECK(make_value(text, std::string_view("lab")));

    DatapointValue boxed{2.5f};
    CHECK(value_cast<float>(boxed).value() == 2.5f);
    CHECK(value_cast<std::uint8_t>(boxed).error().code == ErrorCode::TypeMismatch);
}

// The type checks (e.g. in stage()) rely on this index; a shift in the
// variant order would show up here.
TEST_CASE("value_index_for maps every wire type onto the variant")
{
    CHECK(value_index_for(DatapointType::Bool) == 0);
    CHECK(value_index_for(DatapointType::U8) == 1);
    CHECK(value_index_for(DatapointType::Enum) == 1);
    CHECK(value_index_for(DatapointType::U16) == 2);
    CHECK(value_index_for(DatapointType::U32) == 3);
    CHECK(value_index_for(DatapointType::U64) == 4);
    CHECK(value_index_for(DatapointType::I8) == 5);
    CHECK(value_index_for(DatapointType::I16) == 6);
    CHECK(value_index_for(DatapointType::I32) == 7);
    CHECK(value_index_for(DatapointType::F32) == 8);
    CHECK(value_index_for(DatapointType::Str) == 9);
    // The variant index agrees with datapoint_value_type.
    STATIC_CHECK(std::is_same_v<datapoint_value_type_t<DatapointType::Enum>, std::uint8_t>);
    STATIC_CHECK(std::is_same_v<datapoint_value_type_t<DatapointType::U64>, std::uint64_t>);
}

TEST_CASE("display strings use unit and decimals from the annotations")
{
    const auto& pressure = catalog::at(dp::Fon_Current_Pressure);   // bar, 2 decimals
    CHECK(to_display_string(pressure, DatapointValue{2.5f}) == "2.50 bar");

    const auto& flag = catalog::at(dp::Fon_Pressure_Manual);
    CHECK(to_display_string(flag, DatapointValue{true}) == "true");

    const auto& serial = catalog::at(dp::Device_Serial_Number);
    CHECK(to_display_string(serial, DatapointValue{std::uint64_t{0xABCD}}) == "000000000000ABCD");

    const auto& i8 = first_of(DatapointType::I8);
    const std::string negative = to_display_string(i8, DatapointValue{std::int8_t{-5}});
    CHECK(negative.rfind("-5", 0) == 0);

    const auto& text = catalog::at(dp::Network_SSID);
    CHECK(to_display_string(text, DatapointValue{std::string("lab")}) == "lab");
}

// Regression: NaN passed the range check because both comparisons with
// NaN are false; infinity also got through for unbounded datapoints.
TEST_CASE("validate rejects non-finite float values")
{
    const auto& pressure = catalog::at(dp::Fon_Min_Pressure);
    for (float bad : {std::numeric_limits<float>::quiet_NaN(),
                      std::numeric_limits<float>::infinity(),
                      -std::numeric_limits<float>::infinity()}) {
        auto status = validate(pressure, DatapointValue{bad});
        REQUIRE_FALSE(status.has_value());
        CHECK(status.error().code == ErrorCode::OutOfRange);
    }
}

// Regression: strtoull accepted leading whitespace and signs, so "-1"
// became 0xFFFFFFFFFFFFFFFF.
TEST_CASE("U64 hex parsing rejects signs and leading whitespace")
{
    const auto& serial = catalog::at(dp::Device_Serial_Number);
    CHECK_FALSE(value_from_json(serial, "-1"));
    CHECK_FALSE(value_from_json(serial, "+1"));
    CHECK_FALSE(value_from_json(serial, " ff"));
    CHECK_FALSE(value_from_json(serial, "\tff"));
    CHECK(decodes_to<std::uint64_t>(serial, "ff", 255u));
}

// Regression: a number outside the float range was converted to float
// unchecked (undefined behaviour).
TEST_CASE("F32 decoding rejects numbers beyond the float range")
{
    const auto& pressure = catalog::at(dp::Fon_Min_Pressure);
    for (double huge : {1e300, -1e300}) {
        auto value = value_from_json(pressure, huge);
        REQUIRE_FALSE(value.has_value());
        CHECK(value.error().code == ErrorCode::OutOfRange);
    }
    CHECK(value_from_json(pressure, 3.5).has_value());
}
