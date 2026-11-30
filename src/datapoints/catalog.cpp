// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Catalog lookup (name -> descriptor) and enum names of the datapoint types.
#include "fountainer/datapoints/catalog.hpp"

#include <array>
#include <unordered_map>

namespace fountainer {

// Wire type in upper case, which is also how it appears in the codec's
// error messages.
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

std::string_view to_string(Access access) noexcept
{
    switch (access) {
    case Access::ReadOnly:  return "RO";
    case Access::ReadWrite: return "RW";
    case Access::WriteOnly: return "WO";
    }
    return "?";
}

std::string_view to_string(Persistence persistence) noexcept
{
    switch (persistence) {
    case Persistence::Volatile: return "VOLATILE";
    case Persistence::Nvs:      return "NVS";
    case Persistence::Static:   return "STATIC";
    }
    return "?";
}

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

// Name index built once — dp_read/dp_report look up as many as ~140 names
// per frame, linear search would be noticeable there.
// The map is deliberately never freed so that find() still works during
// static destruction at program exit.
const std::unordered_map<std::string_view, const DatapointDescriptor*>& index()
{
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

const DatapointDescriptor* find(std::string_view name) noexcept
{
    const auto& map = index();
    const auto it = map.find(name);
    return it == map.end() ? nullptr : it->second;
}

std::vector<std::string_view> all_names()
{
    return collect([](const DatapointDescriptor&) { return true; });
}

// Names with exactly this access mode (RW does not include RO/WO).
std::vector<std::string_view> names_with_access(Access access)
{
    return collect([access](const DatapointDescriptor& d) { return d.access == access; });
}

std::vector<std::string_view> names_with_persistence(Persistence persistence)
{
    return collect([persistence](const DatapointDescriptor& d) {
        return d.persistence == persistence;
    });
}

std::vector<std::string_view> names_with_poll_class(PollClass poll_class)
{
    return collect([poll_class](const DatapointDescriptor& d) {
        return d.poll_class == poll_class;
    });
}

}  // namespace catalog
}  // namespace fountainer
