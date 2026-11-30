// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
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

// Alle Deskriptoren in Katalogreihenfolge (Index == DatapointId).
[[nodiscard]] inline std::span<const DatapointDescriptor> all() noexcept
{
    return {kDatapointDescriptors.data(), kDatapointDescriptors.size()};
}

// nullptr bei unbekanntem Namen — unbekannte Datenpunkte sind ein
// erwartbarer Zustand (neuere Firmware), kein Programmfehler.
[[nodiscard]] const DatapointDescriptor* find(std::string_view name) noexcept;

// Zugriff per Index; ungueltiger Index wirft std::out_of_range.
[[nodiscard]] inline const DatapointDescriptor& at(std::uint16_t index)
{
    return kDatapointDescriptors.at(index);
}

// Zugriff per DatapointId; ein Wert ausserhalb des Enums wirft
// std::out_of_range.
[[nodiscard]] inline const DatapointDescriptor& at(DatapointId id)
{
    return kDatapointDescriptors.at(static_cast<std::uint16_t>(id));
}

// Deskriptor zu einer typisierten Konstante (dp::...); ohne Bereichs-
// pruefung, weil der Index aus dem generierten Katalog stammt.
template <AnyDatapoint DP>
[[nodiscard]] constexpr const DatapointDescriptor& at(const DP& datapoint) noexcept
{
    return kDatapointDescriptors[datapoint.index];
}

// Alle kDatapointCount Wire-Namen in Katalogreihenfolge.
[[nodiscard]] std::vector<std::string_view> all_names();

// Gefilterte Namenslisten (Katalogreihenfolge), z. B. fuer Tools/GUI.
// Namen mit genau dieser Zugriffsart (RW schliesst RO/WO nicht ein).
[[nodiscard]] std::vector<std::string_view> names_with_access(Access access);
// Namen mit dieser Persistenzklasse.
[[nodiscard]] std::vector<std::string_view> names_with_persistence(Persistence p);
// Namen, die das Poll-Policy-Overlay dieser Klasse zuordnet.
[[nodiscard]] std::vector<std::string_view> names_with_poll_class(PollClass p);

}  // namespace fountainer::catalog
