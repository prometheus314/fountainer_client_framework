// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementation of the DatapointRestoreGuard (save/restore baseline).
#include "fountainer/datapoints/restore_guard.hpp"

#include <algorithm>

#include "fountainer/logging/logger.hpp"

namespace fountainer {

namespace {
constexpr const char* kLogCat = "RESTORE";

// Restore without a feedback path (destructor, move assignment): failure
// and rejection by the device can only be logged there.
void restore_logged(DatapointRestoreGuard& guard)
{
    auto result = guard.restore();
    if (!result) {
        log::error(kLogCat, "baseline restore FAILED: " + result.error().to_string());
    } else if (!result->applied()) {
        log::error(kLogCat, "baseline restore REJECTED by the device");
    }
}
}

// Checks the selection completely BEFORE reading. Strict: if the device
// does not return a requested name, capture() fails.
Result<DatapointRestoreGuard> DatapointRestoreGuard::capture(
    DatapointManager& manager, std::vector<std::string> names)
{
    if (names.empty()) {
        return fail(validation_error(ErrorCode::EmptySelection,
                                     "restore guard needs at least one datapoint"));
    }
    for (const auto& name : names) {
        const DatapointDescriptor* descriptor = catalog::find(name);
        if (descriptor == nullptr) {
            return fail(validation_error(ErrorCode::UnknownDatapoint,
                                         "unknown datapoint '" + name + "'", name));
        }
        if (descriptor->access != Access::ReadWrite) {
            // WO would not be readable, RO not restorable.
            return fail(validation_error(
                ErrorCode::ReadOnlyDatapoint,
                name + " is not read-write — baseline cannot be restored", name));
        }
    }

    auto baseline = manager.read_names(names);
    if (!baseline) return fail(baseline.error());
    // Every requested point must have arrived: a missing value would be
    // silently skipped on restore.
    for (const auto& name : names) {
        if (!baseline->values().contains(name)) {
            return fail(validation_error(
                ErrorCode::UnknownDatapoint,
                "device did not return '" + name + "' — baseline incomplete", name));
        }
    }
    return DatapointRestoreGuard(manager, std::move(*baseline));
}

Result<DatapointRestoreGuard> DatapointRestoreGuard::capture_all_writable(
    DatapointManager& manager, std::vector<std::string> exclude)
{
    std::vector<std::string> names;
    for (const auto& descriptor : catalog::all()) {
        if (descriptor.access != Access::ReadWrite) continue;
        const std::string name(descriptor.name);
        if (std::find(exclude.begin(), exclude.end(), name) != exclude.end()) {
            continue;
        }
        names.push_back(name);
    }
    // Unlike capture(), tolerant: the catalog can be newer than the
    // firmware. Points the device does not return cannot have been changed
    // by it either; they are then missing from baseline().
    auto baseline = manager.read_names(std::move(names));
    if (!baseline) return fail(baseline.error());
    return DatapointRestoreGuard(manager, std::move(*baseline));
}

// Blocks (synchronous write), so must not happen on the IO thread.
DatapointRestoreGuard::~DatapointRestoreGuard()
{
    if (armed_) restore_logged(*this);
}

// Disarms the source so that exactly ONE guard restores (important for
// returning from capture()).
DatapointRestoreGuard::DatapointRestoreGuard(DatapointRestoreGuard&& other) noexcept
    : manager_(other.manager_),
      baseline_(std::move(other.baseline_)),
      armed_(other.armed_)
{
    other.armed_ = false;
}

// A target guard that is still armed restores its own baseline first.
DatapointRestoreGuard& DatapointRestoreGuard::operator=(
    DatapointRestoreGuard&& other) noexcept
{
    if (this != &other) {
        if (armed_) restore_logged(*this);
        manager_ = other.manager_;
        baseline_ = std::move(other.baseline_);
        armed_ = other.armed_;
        other.armed_ = false;
    }
    return *this;
}

// Disarmed right at the start: even after a failure the destructor does
// not try again.
Result<WriteResult> DatapointRestoreGuard::restore()
{
    armed_ = false;
    DatapointWriteSet changes;
    for (const auto& [name, value] : baseline_.values()) {
        if (auto status = changes.set(name, value); !status) {
            return fail(status.error());
        }
    }
    return manager_->write(changes);
}

}  // namespace fountainer
