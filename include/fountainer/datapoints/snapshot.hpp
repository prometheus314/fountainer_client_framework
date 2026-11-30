// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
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

// Guete eines Cachewerts. Der Manager setzt Good beim Empfang und Stale
// nach einem Verbindungsverlust (mark_all_stale()).
enum class DataQuality : std::uint8_t {
    Unknown,   // noch nie empfangen
    Good,      // frisch
    Stale,     // Verbindung war seitdem weg (Konzept §21.3)
    Invalid,   // Wert passte nicht zum Katalog
};

// snake_case-Name der Quelle fuer Logs/CLI ("periodic_poll", ...).
std::string_view to_string(DatapointSource source) noexcept;
// snake_case-Name der Guete fuer Logs/CLI ("good", "stale", ...).
std::string_view to_string(DataQuality quality) noexcept;

// Cacheeintrag eines Datenpunkts in dynamischer Form: letzter Wert,
// lokaler Empfangszeitpunkt, Herkunft und Guete.
struct CachedValue {
    DatapointValue value{};
    std::chrono::steady_clock::time_point received_at{};
    DatapointSource source = DatapointSource::ExplicitRead;
    DataQuality quality = DataQuality::Unknown;
    // seq des dp_report, aus dem der Wert stammt; nullopt bei Werten aus
    // Read-Antworten und Write-Readbacks.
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
    // Nach Wire-Namen sortiert; std::less<> erlaubt Suche per string_view.
    using Map = std::map<std::string, DatapointValue, std::less<>>;

    // Wert eintragen oder ersetzen (Befuellung durch Manager/Tests).
    void set(std::string name, DatapointValue value)
    {
        values_.insert_or_assign(std::move(name), std::move(value));
    }
    // Namen vermerken, der nicht im Katalog steht oder nicht dekodierbar war.
    void add_unknown(std::string name) { unknown_.push_back(std::move(name)); }

    // true, wenn der Snapshot einen dekodierten Wert fuer name enthaelt.
    [[nodiscard]] bool contains(std::string_view name) const
    {
        return values_.find(name) != values_.end();
    }

    // Dynamischer Zugriff; nullptr, wenn name fehlt. Der Zeiger gilt, bis
    // der Snapshot veraendert oder zerstoert wird.
    [[nodiscard]] const DatapointValue* find(std::string_view name) const
    {
        const auto it = values_.find(name);
        return it == values_.end() ? nullptr : &it->second;
    }

    // Typisierter Zugriff. Fehler: UnknownDatapoint, wenn der Punkt nicht
    // im Snapshot ist; TypeMismatch, wenn der Wert einen anderen Typ traegt.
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

    // Alle dekodierten Werte (Wire-Name -> Wert).
    [[nodiscard]] const Map& values() const noexcept { return values_; }
    // Namen ohne dekodierten Wert: nicht im Katalog, nicht dekodierbar oder
    // vom Geraet als unbekannt gemeldet.
    [[nodiscard]] const std::vector<std::string>& unknown() const noexcept
    {
        return unknown_;
    }
    // Anzahl dekodierter Werte; unknown() zaehlt nicht mit.
    [[nodiscard]] std::size_t size() const noexcept { return values_.size(); }
    // true, wenn kein dekodierter Wert enthalten ist (unknown() egal).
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

    // true nur bei status == "applied"; alles andere gilt als abgelehnt.
    [[nodiscard]] bool applied() const noexcept { return status == "applied"; }
};

}  // namespace fountainer
