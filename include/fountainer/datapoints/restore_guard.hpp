// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// DatapointRestoreGuard (Konzept §25.4): sichert VOR einem Test die
// Baseline einer schreibbaren Auswahl und restauriert sie beim Verlassen
// des Scopes — auch im Fehler-/Exceptionpfad (best effort).
//
//   auto guard = DatapointRestoreGuard::capture(client.datapoints(),
//                                              {"Fon_Min_Pressure", ...});
//   if (!guard) ...;              // Baseline-Read fehlgeschlagen
//   ... Testschreibzugriffe ...
//   auto restored = guard->restore();   // explizit, mit Ergebnispruefung
//
// Ohne explizites restore() restauriert der Destruktor; dismiss() beendet
// ohne Restore (z. B. wenn die Werte absichtlich bleiben sollen).
#pragma once

#include <string>
#include <vector>

#include <fountainer/datapoints/manager.hpp>

namespace fountainer {

class DatapointRestoreGuard {
public:
    // Liest die Baseline SOFORT (synchron; nicht vom IO-Thread rufen).
    // Nicht schreibbare oder unbekannte Namen sind ein Fehler — eine
    // Baseline, die sich nicht restaurieren laesst, waere wertlos.
    static Result<DatapointRestoreGuard> capture(DatapointManager& manager,
                                                 std::vector<std::string> names);

    // Alle schreibbaren RW-Datenpunkte ausser den uebergebenen Ausnahmen
    // (z. B. Kommando-Punkte wie Network_Save/Log_Command).
    static Result<DatapointRestoreGuard> capture_all_writable(
        DatapointManager& manager, std::vector<std::string> exclude = {});

    ~DatapointRestoreGuard();

    DatapointRestoreGuard(DatapointRestoreGuard&& other) noexcept;
    DatapointRestoreGuard& operator=(DatapointRestoreGuard&& other) noexcept;
    DatapointRestoreGuard(const DatapointRestoreGuard&) = delete;
    DatapointRestoreGuard& operator=(const DatapointRestoreGuard&) = delete;

    // Baseline atomar zurueckschreiben; danach ist der Guard entschaerft.
    Result<WriteResult> restore();

    // Entschaerfen ohne Restore.
    void dismiss() noexcept { armed_ = false; }

    [[nodiscard]] bool armed() const noexcept { return armed_; }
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
