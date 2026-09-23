// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Wertesammlungen und Cache-Typen des DatapointManagers (Konzept §11.5).
#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <fountainer/datapoints/codec.hpp>
#include <fountainer/datapoints/datapoint.hpp>

namespace fountainer {

// Woher stammt ein Cachewert?
enum class DatapointSource : std::uint8_t {
    ExplicitRead,        // read()/read_all() der Anwendung
    PeriodicPoll,        // DatapointPoller
    UnsolicitedReport,   // Push-dp_report des Geraets
    WriteReadback,       // readback aus dp_write_result
};

enum class DataQuality : std::uint8_t {
    Unknown,   // noch nie empfangen
    Good,      // frisch
    Stale,     // Verbindung war seitdem weg (Konzept §21.3)
    Invalid,   // Wert passte nicht zum Katalog
};

std::string_view to_string(DatapointSource source) noexcept;
std::string_view to_string(DataQuality quality) noexcept;

struct CachedValue {
    DatapointValue value{};
    std::chrono::steady_clock::time_point received_at{};
    DatapointSource source = DatapointSource::ExplicitRead;
    DataQuality quality = DataQuality::Unknown;
    std::optional<std::uint32_t> report_sequence;
};

// Typisierte Sicht auf einen Cacheeintrag.
template <typename T>
struct CachedDatapoint {
    T value;
    std::chrono::steady_clock::time_point received_at;
    DatapointSource source;
    DataQuality quality;
    std::optional<std::uint32_t> report_sequence;
};

// Ergebnis eines (Batch-)Reads: Wire-Name -> Wert. Unbekannte oder nicht
// dekodierbare Namen landen getrennt, statt den ganzen Read zu verwerfen.
class DatapointSnapshot {
public:
    using Map = std::map<std::string, DatapointValue, std::less<>>;

    void set(std::string name, DatapointValue value)
    {
        values_.insert_or_assign(std::move(name), std::move(value));
    }
    void add_unknown(std::string name) { unknown_.push_back(std::move(name)); }

    [[nodiscard]] bool contains(std::string_view name) const
    {
        return values_.find(name) != values_.end();
    }

    [[nodiscard]] const DatapointValue* find(std::string_view name) const
    {
        const auto it = values_.find(name);
        return it == values_.end() ? nullptr : &it->second;
    }

    template <ReadableDatapoint DP>
    [[nodiscard]] Result<typename DP::value_type> get(const DP& datapoint) const
    {
        const DatapointValue* value = find(datapoint.name);
        if (value == nullptr) {
            return fail(validation_error(ErrorCode::UnknownDatapoint,
                                         std::string(datapoint.name) +
                                             " is not part of this snapshot",
                                         std::string(datapoint.name)));
        }
        return value_cast<typename DP::value_type>(*value);
    }

    [[nodiscard]] const Map& values() const noexcept { return values_; }
    [[nodiscard]] const std::vector<std::string>& unknown() const noexcept
    {
        return unknown_;
    }
    [[nodiscard]] std::size_t size() const noexcept { return values_.size(); }
    [[nodiscard]] bool empty() const noexcept { return values_.empty(); }

private:
    Map values_;
    std::vector<std::string> unknown_;
};

// Ein Fehlereintrag aus dp_write_result.errors ({"Foo":"out_of_range"}).
struct WriteError {
    std::string datapoint;
    std::string reason;
};

// Ergebnis eines dp_write (Konzept §19.3). Transport-Erfolg + Remote-
// Ablehnung ist der NORMALFALL einer Validierungsverletzung — deshalb kein
// Error, sondern applied() == false.
struct WriteResult {
    std::string status;                       // "applied" | "rejected"
    std::vector<WriteError> errors;
    std::optional<std::string> warning;       // "nvs_save_failed"
    std::optional<std::uint8_t> network_save; // ausgefuehrter Network_Save
    DatapointSnapshot readback;

    [[nodiscard]] bool applied() const noexcept { return status == "applied"; }
};

}  // namespace fountainer
