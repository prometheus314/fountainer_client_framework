// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementierung des DatapointRestoreGuard (Baseline sichern/restaurieren).
#include "fountainer/datapoints/restore_guard.hpp"

#include <algorithm>

#include "fountainer/logging/logger.hpp"

namespace fountainer {

namespace {
// Logger-Kategorie aller Meldungen dieser Datei.
constexpr const char* kLogCat = "RESTORE";

// Restore ohne Rueckmeldeweg (Destruktor, Move-Zuweisung): Fehlschlag und
// Ablehnung durch das Geraet lassen sich dort nur loggen.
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

// Prueft die Auswahl vollstaendig, BEVOR gelesen wird, und liest dann die
// Baseline blockierend in einem Request. Strikt: liefert das Geraet einen
// angefragten Namen nicht, scheitert capture() (UnknownDatapoint). Der
// Guard haelt nur einen Zeiger auf den Manager — dieser muss den Guard
// ueberleben.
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
            // WO waere nicht lesbar, RO nicht restaurierbar.
            return fail(validation_error(
                ErrorCode::ReadOnlyDatapoint,
                name + " is not read-write — baseline cannot be restored", name));
        }
    }

    auto baseline = manager.read_names(names);
    if (!baseline) return fail(baseline.error());
    // Jeder angefragte Punkt muss angekommen sein: ein fehlender Wert
    // wuerde beim Restore stillschweigend ausgelassen.
    for (const auto& name : names) {
        if (!baseline->values().contains(name)) {
            return fail(validation_error(
                ErrorCode::UnknownDatapoint,
                "device did not return '" + name + "' — baseline incomplete", name));
        }
    }
    return DatapointRestoreGuard(manager, std::move(*baseline));
}

// Sammelt alle RW-Punkte des Katalogs (WO-Punkte sind nicht lesbar und
// fallen weg), laesst die Ausnahmen aus und delegiert an capture().
// Unbekannte Namen in exclude werden stillschweigend ignoriert; bleibt
// nichts uebrig, meldet capture() EmptySelection.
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
    // Anders als capture() tolerant: der Katalog kann neuer sein als die
    // Firmware. Punkte, die das Geraet nicht liefert, kann es auch nicht
    // veraendert haben; sie fehlen dann in baseline().
    auto baseline = manager.read_names(std::move(names));
    if (!baseline) return fail(baseline.error());
    return DatapointRestoreGuard(manager, std::move(*baseline));
}

// Restauriert, falls noch scharf. Das blockiert (synchroner Write), darf
// also nicht auf dem IO-Thread passieren. Ein Destruktor kann keinen
// Fehler melden, deshalb werden Fehlschlag und Ablehnung nur geloggt.
DatapointRestoreGuard::~DatapointRestoreGuard()
{
    if (armed_) restore_logged(*this);
}

// Uebernimmt Baseline und Scharf-Zustand und entschaerft die Quelle, damit
// genau EIN Guard restauriert (wichtig fuer die Rueckgabe aus capture()).
DatapointRestoreGuard::DatapointRestoreGuard(DatapointRestoreGuard&& other) noexcept
    : manager_(other.manager_),
      baseline_(std::move(other.baseline_)),
      armed_(other.armed_)
{
    other.armed_ = false;
}

// Ein noch scharfer Ziel-Guard restauriert zuerst seine eigene Baseline
// (blockierend, Fehlschlag und Ablehnung werden nur geloggt), erst dann uebernimmt er den
// Zustand der Quelle und entschaerft sie. Selbstzuweisung ist ein No-op.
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

// Schreibt die Baseline als EIN WriteSet zurueck (blockierend). Entschaerft
// wird gleich zu Beginn: auch nach einem Fehlschlag versucht der Destruktor
// es nicht noch einmal. Eine leere Baseline scheitert in write() mit
// EmptySelection. Ablehnung durch das Geraet steht im WriteResult.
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
