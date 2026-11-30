// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// DatapointRestoreGuard (concept §25.4): saves the baseline of a writable
// selection BEFORE a test and restores it on leaving the scope (best
// effort, also on the exception path); dismiss() ends without a restore.
#pragma once

#include <string>
#include <vector>

#include <fountainer/datapoints/manager.hpp>

namespace fountainer {

// Move-only; the manager must outlive the guard. restore() and the
// destructor write synchronously — not on the IO thread.
class DatapointRestoreGuard {
public:
    // Reads the baseline IMMEDIATELY (synchronous; not from the IO thread).
    // Errors: non-writable or unknown names, or the device does not return
    // a point.
    static Result<DatapointRestoreGuard> capture(DatapointManager& manager,
                                                 std::vector<std::string> names);

    // All RW datapoints except exclude (e.g. Network_Save/Log_Command).
    // Points the device does not return (older firmware) are skipped.
    static Result<DatapointRestoreGuard> capture_all_writable(
        DatapointManager& manager, std::vector<std::string> exclude = {});

    // Restores if still armed; a failure is only logged (RESTORE).
    ~DatapointRestoreGuard();

    DatapointRestoreGuard(DatapointRestoreGuard&& other) noexcept;
    // First restores its own still-armed baseline (blocking).
    DatapointRestoreGuard& operator=(DatapointRestoreGuard&& other) noexcept;
    DatapointRestoreGuard(const DatapointRestoreGuard&) = delete;
    DatapointRestoreGuard& operator=(const DatapointRestoreGuard&) = delete;

    // Atomic; disarms even on error or rejection (no second attempt in the
    // destructor). A rejection shows applied() == false.
    Result<WriteResult> restore();

    void dismiss() noexcept { armed_ = false; }

    [[nodiscard]] bool armed() const noexcept { return armed_; }
    // Only points returned by the device.
    [[nodiscard]] const DatapointSnapshot& baseline() const noexcept
    {
        return baseline_;
    }

private:
    DatapointRestoreGuard(DatapointManager& manager, DatapointSnapshot baseline)
        : manager_(&manager), baseline_(std::move(baseline)), armed_(true)
    {
    }

    DatapointManager* manager_ = nullptr;
    DatapointSnapshot baseline_;
    bool armed_ = false;
};

}  // namespace fountainer
