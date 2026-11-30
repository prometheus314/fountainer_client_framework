// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Runtime access to the generated datapoint catalog (concept §12.2).
// read_all() always sends the full name list: with names=[] the firmware
// LOCALLY returns only the VOLATILE points (local_protocol.c).
#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include <fountainer/datapoints/generated.hpp>

namespace fountainer::catalog {

// Catalog order (index == DatapointId).
[[nodiscard]] inline std::span<const DatapointDescriptor> all() noexcept
{
    return {kDatapointDescriptors.data(), kDatapointDescriptors.size()};
}

// nullptr for an unknown name (to be expected with newer firmware).
[[nodiscard]] const DatapointDescriptor* find(std::string_view name) noexcept;

// An invalid index or a value outside the enum throws std::out_of_range.
[[nodiscard]] inline const DatapointDescriptor& at(std::uint16_t index)
{
    return kDatapointDescriptors.at(index);
}

[[nodiscard]] inline const DatapointDescriptor& at(DatapointId id)
{
    return kDatapointDescriptors.at(static_cast<std::uint16_t>(id));
}

// No range check: the index comes from the generated catalog.
template <AnyDatapoint DP>
[[nodiscard]] constexpr const DatapointDescriptor& at(const DP& datapoint) noexcept
{
    return kDatapointDescriptors[datapoint.index];
}

[[nodiscard]] std::vector<std::string_view> all_names();

// Names with exactly this access mode (RW does not include RO/WO).
[[nodiscard]] std::vector<std::string_view> names_with_access(Access access);
[[nodiscard]] std::vector<std::string_view> names_with_persistence(Persistence p);
[[nodiscard]] std::vector<std::string_view> names_with_poll_class(PollClass p);

}  // namespace fountainer::catalog
