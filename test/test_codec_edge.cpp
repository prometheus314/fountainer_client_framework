// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Codec-Grenzfaelle: exakte Ganzzahlgrenzen je Wire-Typ, NaN/Inf, Rundung,
// U64-Hex-Parsing, Float-Praezision der Grenzen, Anzeige-Strings, make_value/
// value_cast, Stringlaengen.
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

#include <fountainer/datapoints/catalog.hpp>
#include <fountainer/datapoints/codec.hpp>

using namespace fountainer;
using nlohmann::json;

namespace {

// Erster Katalogeintrag mit dem gegebenen Wire-Typ, oder nullptr, wenn der
// Katalog diesen Typ gar nicht verwendet.
const DatapointDescriptor* find_of(DatapointType type)
{
    for (const auto& d : catalog::all()) if (d.type == type) return &d;
    return nullptr;
}

// Wie find_of, aber der Typ MUSS im Katalog vorkommen; sonst bricht der Test
// mit einer Exception ab.
const DatapointDescriptor& first_of(DatapointType type)
{
    const auto* d = find_of(type);
    if (d == nullptr) throw std::runtime_error("no datapoint of that type in the catalog");
    return *d;
}

// Wahr, wenn `j` fuer den Deskriptor fehlerfrei decodiert, die Variante
// genau den C++-Typ T haelt und der Wert `expected` entspricht.
template <typename T>
bool decodes_to(const DatapointDescriptor& d, const json& j, T expected)
{
    auto v = value_from_json(d, j);
    return v && std::holds_alternative<T>(*v) && std::get<T>(*v) == expected;
}

}  // namespace

// Fuer jeden ganzzahligen Wire-Typ (U8, U16, U32, I8, I16, ggf. I32) wird
// der groesste bzw. kleinste darstellbare Wert noch decodiert, der erste Wert
// jenseits der Grenze dagegen abgelehnt (bei U8 ausdruecklich als
// OutOfRange). Negative Werte fuer vorzeichenlose Typen sind ebenfalls
// ungueltig. ENUM-Punkte kommen als Zahl und decodieren zu std::uint8_t.
TEST_CASE("integer wire types reject values outside their exact range")
{
    const auto& u8 = first_of(DatapointType::U8);
    CHECK(decodes_to<std::uint8_t>(u8, 255, 255));
    CHECK_FALSE(value_from_json(u8, 256));
    CHECK_FALSE(value_from_json(u8, -1));
    CHECK(value_from_json(u8, 256).error().code == ErrorCode::OutOfRange);

    // ENUM teilt sich Wire-Form und C++-Typ mit U8.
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

    // I32 hat aktuell keinen Katalog-Eintrag; der Codec-Pfad existiert trotzdem.
    if (const auto* i32 = find_of(DatapointType::I32)) {
        CHECK(decodes_to<std::int32_t>(*i32, -2147483648.0, std::numeric_limits<std::int32_t>::min()));
        CHECK(decodes_to<std::int32_t>(*i32, 2147483647.0, std::numeric_limits<std::int32_t>::max()));
        CHECK_FALSE(value_from_json(*i32, 2147483648.0));
    }
}

// Gebrochene JSON-Zahlen fuer Ganzzahltypen werden zum naechsten Wert
// gerundet (7.4 -> 7, 7.6 -> 8), und die Bereichspruefung greift NACH dem
// Runden (255.6 -> 256 ist fuer U8 ungueltig). NaN, Unendlich, Strings,
// Booleans und Objekte sind keine Zahlen und ergeben TypeMismatch.
TEST_CASE("integers round to nearest, never truncate; non-finite is a type error")
{
    const auto& u8 = first_of(DatapointType::U8);
    CHECK(decodes_to<std::uint8_t>(u8, 7.4, 7));
    CHECK(decodes_to<std::uint8_t>(u8, 7.6, 8));
    CHECK(decodes_to<std::uint8_t>(u8, 255.4, 255));
    CHECK_FALSE(value_from_json(u8, 255.6));   // rundet auf 256

    CHECK(value_from_json(u8, std::numeric_limits<double>::quiet_NaN()).error().code == ErrorCode::TypeMismatch);
    CHECK(value_from_json(u8, std::numeric_limits<double>::infinity()).error().code == ErrorCode::TypeMismatch);
    CHECK(value_from_json(u8, "7").error().code == ErrorCode::TypeMismatch);
    CHECK(value_from_json(u8, true).error().code == ErrorCode::TypeMismatch);
    CHECK(value_from_json(u8, json::object()).error().code == ErrorCode::TypeMismatch);
}

// JSON-Typstrenge der uebrigen Wire-Typen beim Decodieren: F32 nimmt ganze
// und gebrochene Zahlen, aber keinen String und kein null; BOOL nur
// true/false (weder 1 noch "true"); STR nur Strings. Beim Lesen wird die
// Stringlaenge nicht begrenzt.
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
    // Lesen prueft KEINE Laenge (neuere Firmware darf laenger liefern).
    CHECK(value_from_json(text, std::string(200, 'x')));
}

// U64 als Hex-String: Klein- und Grossbuchstaben sowie der Maximalwert
// werden decodiert, ein "0x"-Praefix wird toleriert. Leerer String, Text mit
// Leerzeichen oder Nicht-Hex-Zeichen, eine JSON-Zahl und ein 17-stelliger
// (ueberlaufender) Wert werden abgelehnt. Encodiert wird stets mit 16
// Stellen, fuehrenden Nullen und Grossbuchstaben.
TEST_CASE("U64 hex parsing: case-insensitive, no decimal, no garbage, no empty")
{
    const auto& serial = catalog::at(dp::Device_Serial_Number);
    CHECK(decodes_to<std::uint64_t>(serial, "00000000000000ff", 255u));
    CHECK(decodes_to<std::uint64_t>(serial, "FFFFFFFFFFFFFFFF", std::numeric_limits<std::uint64_t>::max()));
    CHECK(decodes_to<std::uint64_t>(serial, "0x10", 16u));   // strtoull base 16 akzeptiert Praefix
    CHECK_FALSE(value_from_json(serial, ""));
    CHECK_FALSE(value_from_json(serial, "12 34"));
    CHECK_FALSE(value_from_json(serial, "xyz"));
    CHECK_FALSE(value_from_json(serial, 255));
    CHECK_FALSE(value_from_json(serial, "1FFFFFFFFFFFFFFFF"));   // 17 Stellen: ERANGE

    // Rueckweg immer 16 Grossbuchstaben.
    CHECK(value_to_json(serial, DatapointValue{std::uint64_t{255}}) == json("00000000000000FF"));
    CHECK(value_to_json(serial, DatapointValue{std::uint64_t{0}}) == json("0000000000000000"));
}

// Beim Encodieren muessen uint8_t/int8_t als JSON-Zahl erscheinen (65 bzw.
// -3) und nicht als Zeichen, wie es bei char-artigen Typen leicht passiert.
// Bool wird zu true/false, F32 zu einer JSON-Gleitkommazahl.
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

// Bereichspruefung von validate() an den Raendern: beide Grenzen (0 und 10)
// sind inklusiv, -0.0 und 0.01f gelten als innerhalb, knapp darunter bzw.
// darueber ergibt OutOfRange mit Datenpunktnamen. Ein falscher Werttyp wird
// vor dem Bereich gemeldet; Punkte mit NaN-Grenzen sowie BOOL/U64 haben
// keine Bereichspruefung, wohl aber die Typpruefung.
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

    // Typfehler vor Bereichsfehler.
    CHECK(validate(min_pressure, DatapointValue{std::uint16_t{1}}).error().code == ErrorCode::TypeMismatch);

    // Unbeschraenkte Punkte (NaN-Grenzen) nehmen alles.
    const auto& pressure = catalog::at(dp::Fon_Current_Pressure);
    REQUIRE(std::isnan(pressure.min));
    CHECK(validate(pressure, DatapointValue{-1000.0f}));
    CHECK(validate(pressure, DatapointValue{1e30f}));

    // Bool und U64: keine Grenzen, aber Typ.
    CHECK(validate(catalog::at(dp::Fon_Pressure_Manual), DatapointValue{false}));
    CHECK_FALSE(validate(catalog::at(dp::Fon_Pressure_Manual), DatapointValue{std::uint8_t{1}}));
    CHECK(validate(catalog::at(dp::Device_Serial_Number), DatapointValue{std::uint64_t{~0ULL}}));
}

// Schreibwerte vom Typ STR duerfen hoechstens 63 Bytes lang sein: 63 und
// der leere String sind gueltig, 64 nicht. Gezaehlt werden Bytes, nicht
// Zeichen: 32 Umlaute (je 2 Bytes in UTF-8) ergeben ValueTooLong.
TEST_CASE("string length limit is exactly 63 bytes (UTF-8 bytes, not characters)")
{
    const auto& ssid = catalog::at(dp::Network_SSID);
    CHECK(validate(ssid, DatapointValue{std::string(63, 'a')}));
    CHECK_FALSE(validate(ssid, DatapointValue{std::string(64, 'a')}));
    CHECK(validate(ssid, DatapointValue{std::string()}));
    // 32 Umlaute = 64 Bytes -> zu lang.
    std::string umlauts;
    for (int i = 0; i < 32; i++) umlauts += "\xc3\xa4";
    CHECK(umlauts.size() == 64);
    CHECK(validate(ssid, DatapointValue{umlauts}).error().code == ErrorCode::ValueTooLong);
}

// make_value() verpackt einen C++-Wert nur dann als DatapointValue, wenn er
// zum Wire-Typ des Deskriptors passt; sonst TypeMismatch mit dem erwarteten
// Typnamen in der Meldung. Fuer STR werden auch String-Literale und
// string_view angenommen. value_cast<T>() holt den Wert typgeprueft wieder
// heraus und meldet bei falschem T ebenfalls TypeMismatch.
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

// value_index_for() ordnet jedem Wire-Typ den Index der passenden
// Alternative in DatapointValue zu; ENUM teilt sich dabei die
// uint8_t-Alternative mit U8. Auf diesem Index beruhen die Typpruefungen
// (z. B. in stage()), eine Verschiebung der Variant-Reihenfolge fiele hier
// auf.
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
    // Der Variant-Index stimmt mit datapoint_value_type ueberein.
    STATIC_CHECK(std::is_same_v<datapoint_value_type_t<DatapointType::Enum>, std::uint8_t>);
    STATIC_CHECK(std::is_same_v<datapoint_value_type_t<DatapointType::U64>, std::uint64_t>);
}

// to_display_string() formatiert Werte fuer die Anzeige: F32 mit den
// annotierten Dezimalstellen und angehaengter Einheit ("2.50 bar"), Bool als
// "true", U64 als 16-stelliges Hex, I8 als Zahl mit Vorzeichen (nicht als
// Zeichen) und Strings unveraendert.
TEST_CASE("display strings use unit and decimals from the annotations")
{
    const auto& pressure = catalog::at(dp::Fon_Current_Pressure);   // bar, 2 Dezimalen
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

// Regression: NaN bestand die Bereichspruefung, weil beide Vergleiche mit
// NaN falsch sind; auch Unendlich ging bei unbeschraenkten Punkten durch.
// Erwartet: nicht endliche F32-Werte werden vor dem Senden abgelehnt.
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

// Regression: strtoull nahm fuehrende Leerzeichen und Vorzeichen an, "-1"
// wurde so zu 0xFFFFFFFFFFFFFFFF. Erwartet: nur Hex-Ziffern (mit optionalem
// 0x-Praefix), alles andere ist ein Typfehler.
TEST_CASE("U64 hex parsing rejects signs and leading whitespace")
{
    const auto& serial = catalog::at(dp::Device_Serial_Number);
    CHECK_FALSE(value_from_json(serial, "-1"));
    CHECK_FALSE(value_from_json(serial, "+1"));
    CHECK_FALSE(value_from_json(serial, " ff"));
    CHECK_FALSE(value_from_json(serial, "\tff"));
    CHECK(decodes_to<std::uint64_t>(serial, "ff", 255u));
}

// Regression: Eine Zahl ausserhalb des float-Bereichs wurde ungeprueft nach
// float gewandelt (undefiniertes Verhalten). Erwartet: OutOfRange.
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
