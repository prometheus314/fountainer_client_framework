// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Katalog-Lookup (Name -> Deskriptor) und Enum-Namen der Datenpunkttypen.
#include "fountainer/datapoints/catalog.hpp"

#include <array>
#include <unordered_map>

namespace fountainer {

// Die vier to_string-Funktionen liefern statische Literale; "?" steht
// jeweils fuer einen Wert ausserhalb des Enums. Hier: Wire-Typ in
// Grossbuchstaben (BOOL, U8, ... STR), so erscheint er auch in den
// Fehlermeldungen des Codecs.
std::string_view to_string(DatapointType type) noexcept
{
    switch (type) {
    case DatapointType::Bool: return "BOOL";
    case DatapointType::U8:   return "U8";
    case DatapointType::U16:  return "U16";
    case DatapointType::U32:  return "U32";
    case DatapointType::U64:  return "U64";
    case DatapointType::I8:   return "I8";
    case DatapointType::I16:  return "I16";
    case DatapointType::I32:  return "I32";
    case DatapointType::F32:  return "F32";
    case DatapointType::Enum: return "ENUM";
    case DatapointType::Str:  return "STR";
    }
    return "?";
}

// Zugriffsart als Kuerzel RO/RW/WO.
std::string_view to_string(Access access) noexcept
{
    switch (access) {
    case Access::ReadOnly:  return "RO";
    case Access::ReadWrite: return "RW";
    case Access::WriteOnly: return "WO";
    }
    return "?";
}

// Persistenzklasse (VOLATILE/NVS/STATIC).
std::string_view to_string(Persistence persistence) noexcept
{
    switch (persistence) {
    case Persistence::Volatile: return "VOLATILE";
    case Persistence::Nvs:      return "NVS";
    case Persistence::Static:   return "STATIC";
    }
    return "?";
}

// Poll-Klasse in der Schreibweise des Enumerators.
std::string_view to_string(PollClass poll_class) noexcept
{
    switch (poll_class) {
    case PollClass::Realtime:  return "Realtime";
    case PollClass::Status:    return "Status";
    case PollClass::Config:    return "Config";
    case PollClass::OnConnect: return "OnConnect";
    case PollClass::Disabled:  return "Disabled";
    }
    return "?";
}

namespace catalog {
namespace {

// Einmalig aufgebauter Namensindex — dp_read/dp_report schlagen pro Frame
// bis zu ~140 Namen nach, lineares Suchen waere dort spuerbar.
// Function-local static: thread-sicher beim ersten Aufruf initialisiert.
// Die Map wird absichtlich nie freigegeben, damit find() auch waehrend der
// statischen Zerstoerung am Programmende noch funktioniert. Die Schluessel
// zeigen in die constexpr-Tabelle und bleiben daher gueltig.
const std::unordered_map<std::string_view, const DatapointDescriptor*>& index()
{
    // Baut den Index genau einmal aus der Deskriptortabelle.
    static const auto* map = [] {
        auto* built =
            new std::unordered_map<std::string_view, const DatapointDescriptor*>();
        built->reserve(kDatapointDescriptors.size() * 2);
        for (const auto& descriptor : kDatapointDescriptors) {
            built->emplace(descriptor.name, &descriptor);
        }
        return built;
    }();
    return *map;
}

// Namen aller Deskriptoren, die das Praedikat erfuellen, in
// Katalogreihenfolge. Gemeinsame Schleife von all_names() und den Filtern.
template <typename Predicate>
std::vector<std::string_view> collect(Predicate predicate)
{
    std::vector<std::string_view> out;
    for (const auto& descriptor : kDatapointDescriptors) {
        if (predicate(descriptor)) out.push_back(descriptor.name);
    }
    return out;
}

}  // namespace

// Exakte, case-sensitive Suche ueber den Namensindex; der Zeiger zeigt in
// die statische Deskriptortabelle und bleibt fuer die Programmlaufzeit
// gueltig. Von jedem Thread aus aufrufbar.
const DatapointDescriptor* find(std::string_view name) noexcept
{
    const auto& map = index();
    const auto it = map.find(name);
    return it == map.end() ? nullptr : it->second;
}

// Alle Namen ueber collect() mit einem Praedikat, das immer zutrifft.
std::vector<std::string_view> all_names()
{
    // Praedikat: jeder Deskriptor zaehlt.
    return collect([](const DatapointDescriptor&) { return true; });
}

// Namen mit genau dieser Zugriffsart (RW schliesst RO/WO nicht ein).
std::vector<std::string_view> names_with_access(Access access)
{
    // Praedikat: Zugriffsart stimmt exakt.
    return collect([access](const DatapointDescriptor& d) { return d.access == access; });
}

// Namen aller Datenpunkte mit der angegebenen Persistenzklasse.
std::vector<std::string_view> names_with_persistence(Persistence persistence)
{
    // Praedikat: Persistenzklasse stimmt.
    return collect([persistence](const DatapointDescriptor& d) {
        return d.persistence == persistence;
    });
}

// Namen aller Datenpunkte, die der Katalog dieser Poll-Klasse zuordnet.
std::vector<std::string_view> names_with_poll_class(PollClass poll_class)
{
    // Praedikat: Poll-Klasse stimmt.
    return collect([poll_class](const DatapointDescriptor& d) {
        return d.poll_class == poll_class;
    });
}

}  // namespace catalog
}  // namespace fountainer
