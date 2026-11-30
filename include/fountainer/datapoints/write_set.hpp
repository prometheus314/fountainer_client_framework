// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Batch write (concept §11.3), atomic like the firmware's dp_write_batch():
// EITHER all points OR none (errors names the offenders).
#pragma once

#include <map>
#include <string>

#include <fountainer/datapoints/catalog.hpp>
#include <fountainer/datapoints/codec.hpp>

namespace fountainer {

// One value per point, a repeated set() replaces it. Pure value type —
// sending goes through DatapointManager::write()/async_write().
class DatapointWriteSet {
public:
    template <WritableDatapoint DP>
    DatapointWriteSet& set(const DP& datapoint, typename DP::value_type value)
    {
        auto boxed = make_value(catalog::at(datapoint), std::move(value));
        // Type errors are ruled out here by the concept.
        values_.insert_or_assign(std::string(datapoint.name), std::move(*boxed));
        return *this;
    }

    // Errors: UnknownDatapoint, ReadOnlyDatapoint, TypeMismatch; the set then
    // stays unchanged. Value ranges are only checked by validate().
    Status set(std::string_view name, DatapointValue value);

    [[nodiscard]] bool empty() const noexcept { return values_.empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return values_.size(); }
    void clear() { values_.clear(); }

    [[nodiscard]] const std::map<std::string, DatapointValue>& values() const noexcept
    {
        return values_;
    }

    // Type, min/max, string length; first error wins. Empty set ->
    // EmptySelection. Cross-field rules: check_cross_constraints().
    [[nodiscard]] Status validate() const;

private:
    std::map<std::string, DatapointValue> values_;
};

}  // namespace fountainer
