// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Datenpunkt-Kerntypen (Konzept §10). Der KATALOG selbst wird aus der
// Firmware-Quelle dp_list.def generiert (datapoints/generated.hpp) — hier
// stehen nur die Typen, die der Generator instanziiert.
//
// Wire-Vertrag (aus datapoints.c:dp_value_to_json verifiziert):
//   BOOL -> JSON-Bool          U8/ENUM/I8/U16/I16/U32/I32/F32 -> JSON-Number
//   U64  -> 16-stelliger HEX-STRING (!)   STR -> JSON-String, < 64 Bytes
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>

namespace fountainer {

enum class DatapointType : std::uint8_t {
    Bool, U8, U16, U32, U64, I8, I16, I32, F32, Enum, Str,
};

enum class Access : std::uint8_t { ReadOnly, ReadWrite, WriteOnly };

enum class Persistence : std::uint8_t { Volatile, Nvs, Static };

// CLIENT-Policy, keine Firmware-Semantik (Konzept §13.3). Quelle:
// tools/client_poll_policy.json — bewusst NICHT in dp_list.def.
// (GCC meldet faelschlich -Wshadow gegen das globale `Status`-Alias —
// scoped-enum-Enumeratoren schatten nichts.)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
enum class PollClass : std::uint8_t { Realtime, Status, Config, OnConnect, Disabled };
#pragma GCC diagnostic pop

std::string_view to_string(DatapointType type) noexcept;
std::string_view to_string(Access access) noexcept;
std::string_view to_string(Persistence persistence) noexcept;
std::string_view to_string(PollClass poll_class) noexcept;

// Maximale Nutzlaenge eines STR-Datenpunkts. Die Firmware reserviert
// DP_STR_MAX = 64 Byte inklusive NUL und lehnt laengere Werte mit
// "too_long" ab (datapoints.c:dp_value_from_json).
inline constexpr std::size_t kDatapointStringMax = 63;

// UI-/Darstellungs-Metadaten aus den /*@ ... @*/-Annotationen der
// dp_list.def. Rein informativ — die Firmware validiert unabhaengig davon.
struct DatapointMetadata {
    std::string_view unit;       // "bar", "°C", "s", ... ("" = keine Einheit)
    int decimals = -1;           // -1 = keine Empfehlung
    double deadband = 0.0;       // analoge On-Change-Schwelle
    std::string_view value_map;  // "state", "reset", "power", ...
    std::string_view format;     // z. B. "datetime"
};

// Laufzeitbeschreibung eines Datenpunkts (generierte constexpr-Tabelle).
struct DatapointDescriptor {
    std::uint16_t index;          // Position im Katalog == DatapointId
    std::string_view name;        // Wire-Name, identisch zur Firmware
    DatapointType type;
    Access access;
    Persistence persistence;
    std::uint16_t nvs_id;         // 0 fuer VOLATILE/STATIC
    double default_value;
    double min;                   // NaN = unbeschraenkt
    double max;                   // NaN = unbeschraenkt
    DatapointMetadata metadata;
    PollClass poll_class;

    [[nodiscard]] constexpr bool writable() const noexcept
    {
        return access == Access::ReadWrite || access == Access::WriteOnly;
    }
    [[nodiscard]] constexpr bool readable() const noexcept
    {
        return access != Access::WriteOnly;
    }
    [[nodiscard]] constexpr bool numeric() const noexcept
    {
        return type != DatapointType::Bool && type != DatapointType::Str &&
               type != DatapointType::U64;
    }
};

// Typisierte Konstante. Traegt bewusst nur Identitaet — Constraints und
// Metadaten kommen ueber descriptor() aus der einen generierten Tabelle
// (kein zweiter, driftender Datenbestand).
template <typename T, Access A, Persistence P>
struct Datapoint {
    using value_type = T;

    static constexpr Access access = A;
    static constexpr Persistence persistence = P;

    std::uint16_t index;
    std::string_view name;

    [[nodiscard]] constexpr const DatapointDescriptor& descriptor() const noexcept;
};

// Compile-Time-Schutz gegen Schreibzugriffe auf RO-Punkte (Konzept §10.4).
template <typename DP>
concept AnyDatapoint = requires {
    typename DP::value_type;
    { DP::access } -> std::convertible_to<Access>;
};

template <typename DP>
concept WritableDatapoint =
    AnyDatapoint<DP> &&
    (DP::access == Access::ReadWrite || DP::access == Access::WriteOnly);

template <typename DP>
concept ReadableDatapoint = AnyDatapoint<DP> && (DP::access != Access::WriteOnly);

// Mappt einen Wire-Typ auf den C++-Werttyp — vom Generator verwendet und
// fuer generischen Anwendungscode nutzbar.
template <DatapointType Type>
struct datapoint_value_type;

template <> struct datapoint_value_type<DatapointType::Bool> { using type = bool; };
template <> struct datapoint_value_type<DatapointType::U8>   { using type = std::uint8_t; };
template <> struct datapoint_value_type<DatapointType::U16>  { using type = std::uint16_t; };
template <> struct datapoint_value_type<DatapointType::U32>  { using type = std::uint32_t; };
template <> struct datapoint_value_type<DatapointType::U64>  { using type = std::uint64_t; };
template <> struct datapoint_value_type<DatapointType::I8>   { using type = std::int8_t; };
template <> struct datapoint_value_type<DatapointType::I16>  { using type = std::int16_t; };
template <> struct datapoint_value_type<DatapointType::I32>  { using type = std::int32_t; };
template <> struct datapoint_value_type<DatapointType::F32>  { using type = float; };
template <> struct datapoint_value_type<DatapointType::Enum> { using type = std::uint8_t; };
template <> struct datapoint_value_type<DatapointType::Str>  { using type = std::string; };

template <DatapointType Type>
using datapoint_value_type_t = typename datapoint_value_type<Type>::type;

}  // namespace fountainer
