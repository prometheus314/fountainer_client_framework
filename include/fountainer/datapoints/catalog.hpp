// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Laufzeitzugriff auf den generierten Datenpunktkatalog (Konzept §12.2).
// Wichtig fuer read_all(): die Firmware liefert bei names=[] LOKAL nur die
// VOLATILE-Punkte — deshalb wird immer die vollstaendige Namensliste
// gesendet (local_protocol.c:cb_local_fill_snapshot).
#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include <fountainer/datapoints/generated.hpp>

namespace fountainer::catalog {

[[nodiscard]] inline std::span<const DatapointDescriptor> all() noexcept
{
    return {kDatapointDescriptors.data(), kDatapointDescriptors.size()};
}

// nullptr bei unbekanntem Namen — unbekannte Datenpunkte sind ein
// erwartbarer Zustand (neuere Firmware), kein Programmfehler.
[[nodiscard]] const DatapointDescriptor* find(std::string_view name) noexcept;

[[nodiscard]] inline const DatapointDescriptor& at(std::uint16_t index)
{
    return kDatapointDescriptors.at(index);
}

[[nodiscard]] inline const DatapointDescriptor& at(DatapointId id)
{
    return kDatapointDescriptors.at(static_cast<std::uint16_t>(id));
}

template <AnyDatapoint DP>
[[nodiscard]] constexpr const DatapointDescriptor& at(const DP& datapoint) noexcept
{
    return kDatapointDescriptors[datapoint.index];
}

// Alle kDatapointCount Wire-Namen in Katalogreihenfolge.
[[nodiscard]] std::vector<std::string_view> all_names();

[[nodiscard]] std::vector<std::string_view> names_with_access(Access access);
[[nodiscard]] std::vector<std::string_view> names_with_persistence(Persistence p);
[[nodiscard]] std::vector<std::string_view> names_with_poll_class(PollClass p);

}  // namespace fountainer::catalog
