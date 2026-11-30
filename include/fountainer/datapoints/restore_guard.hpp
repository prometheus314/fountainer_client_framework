// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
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

// Scope-Guard um eine gesicherte Baseline. Nur verschiebbar; der Manager
// muss den Guard ueberleben. restore() und der Destruktor schreiben
// synchron und duerfen deshalb nicht auf dem IO-Thread laufen.
class DatapointRestoreGuard {
public:
    // Liest die Baseline SOFORT (synchron; nicht vom IO-Thread rufen).
    // Nicht schreibbare oder unbekannte Namen sind ein Fehler — eine
    // Baseline, die sich nicht restaurieren laesst, waere wertlos.
    // Ebenso ein Fehler: das Geraet liefert einen angefragten Punkt nicht.
    static Result<DatapointRestoreGuard> capture(DatapointManager& manager,
                                                 std::vector<std::string> names);

    // Alle schreibbaren RW-Datenpunkte ausser den uebergebenen Ausnahmen
    // (z. B. Kommando-Punkte wie Network_Save/Log_Command).
    // Punkte, die das Geraet nicht liefert (aeltere Firmware), werden hier
    // uebergangen statt als Fehler gemeldet.
    static Result<DatapointRestoreGuard> capture_all_writable(
        DatapointManager& manager, std::vector<std::string> exclude = {});

    // Restauriert, falls noch scharf; ein Fehlschlag oder eine Ablehnung
    // wird nur geloggt (Kategorie RESTORE).
    ~DatapointRestoreGuard();

    // Verschieben uebertraegt Baseline und Scharfschaltung; die Quelle ist
    // danach entschaerft.
    DatapointRestoreGuard(DatapointRestoreGuard&& other) noexcept;
    // Wie oben; restauriert zuvor die eigene, noch scharfe Baseline
    // (blockierend, Fehlschlag wird nur geloggt).
    DatapointRestoreGuard& operator=(DatapointRestoreGuard&& other) noexcept;
    DatapointRestoreGuard(const DatapointRestoreGuard&) = delete;
    DatapointRestoreGuard& operator=(const DatapointRestoreGuard&) = delete;

    // Baseline atomar zurueckschreiben; danach ist der Guard entschaerft.
    // Entschaerft auch bei Fehler oder Ablehnung (kein zweiter Versuch im
    // Destruktor); eine Ablehnung zeigt applied() == false.
    Result<WriteResult> restore();

    // Entschaerfen ohne Restore.
    void dismiss() noexcept { armed_ = false; }

    // true, solange der Destruktor noch restaurieren wuerde.
    [[nodiscard]] bool armed() const noexcept { return armed_; }
    // Die beim capture() gelesenen Werte (nur vom Geraet gelieferte Punkte).
    [[nodiscard]] const DatapointSnapshot& baseline() const noexcept
    {
        return baseline_;
    }

private:
    // Nur ueber capture() erreichbar; erzeugt einen scharfen Guard.
    DatapointRestoreGuard(DatapointManager& manager, DatapointSnapshot baseline)
        : manager_(&manager), baseline_(std::move(baseline)), armed_(true)
    {
    }

    DatapointManager* manager_ = nullptr;
    DatapointSnapshot baseline_;
    bool armed_ = false;
};

}  // namespace fountainer
