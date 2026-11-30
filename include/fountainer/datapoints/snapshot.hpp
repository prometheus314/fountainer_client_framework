// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Value collections and cache types of the DatapointManager (concept §11.5).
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

enum class DatapointSource : std::uint8_t {
    ExplicitRead,        // the application's read()/read_all()
    PeriodicPoll,        // DatapointPoller
    UnsolicitedReport,   // push dp_report from the device
    WriteReadback,       // readback from dp_write_result
};

// The manager sets Good on receipt and Stale after a connection loss.
enum class DataQuality : std::uint8_t {
    Unknown,   // never received yet
    Good,      // fresh
    Stale,     // connection was lost since then (concept §21.3)
    Invalid,   // value did not match the catalog
};

// snake_case names for logs/CLI ("periodic_poll", "stale", ...).
std::string_view to_string(DatapointSource source) noexcept;
std::string_view to_string(DataQuality quality) noexcept;

struct CachedValue {
    DatapointValue value{};
    std::chrono::steady_clock::time_point received_at{};
    DatapointSource source = DatapointSource::ExplicitRead;
    DataQuality quality = DataQuality::Unknown;
    // seq of the dp_report; nullopt for read responses and write readbacks.
    std::optional<std::uint32_t> report_sequence;
};

template <typename T>
struct CachedDatapoint {
    T value;
    std::chrono::steady_clock::time_point received_at;
    DatapointSource source;
    DataQuality quality;
    std::optional<std::uint32_t> report_sequence;
};

// Result of a (batch) read: wire name -> value. Unknown or undecodable
// names are kept separately instead of discarding the whole read.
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

    // nullptr if name is missing.
    [[nodiscard]] const DatapointValue* find(std::string_view name) const
    {
        const auto it = values_.find(name);
        return it == values_.end() ? nullptr : &it->second;
    }

    // Errors: UnknownDatapoint (not in the snapshot), TypeMismatch.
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
    // Not in the catalog, undecodable, or reported as unknown by the device.
    [[nodiscard]] const std::vector<std::string>& unknown() const noexcept
    {
        return unknown_;
    }
    // unknown() is not counted.
    [[nodiscard]] std::size_t size() const noexcept { return values_.size(); }
    [[nodiscard]] bool empty() const noexcept { return values_.empty(); }

private:
    Map values_;
    std::vector<std::string> unknown_;
};

// One error entry from dp_write_result.errors ({"Foo":"out_of_range"}).
struct WriteError {
    std::string datapoint;
    std::string reason;
};

// Concept §19.3: a remote rejection is the NORMAL CASE of a validation
// violation — not an Error, but applied() == false.
struct WriteResult {
    std::string status;                       // "applied" | "rejected"
    std::vector<WriteError> errors;
    std::optional<std::string> warning;       // "nvs_save_failed"
    std::optional<std::uint8_t> network_save; // executed Network_Save
    DatapointSnapshot readback;

    [[nodiscard]] bool applied() const noexcept { return status == "applied"; }
};

}  // namespace fountainer
