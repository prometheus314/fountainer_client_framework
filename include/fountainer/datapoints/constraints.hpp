// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Cross-Field-Constraints — SPIEGEL von dp_constraints_ok() der Firmware
// (datapoints.c §9, Spec §11.2). Reine Vorvalidierung fuer schnelles
// Feedback in Editoren; autoritativ bleibt IMMER die Firmware (§11.7).
// Bei Regelaenderungen ZUERST dort abgleichen.
//
//   Fon_Alert_Low_Pressure < Fon_Min_Pressure < Fon_Max_Pressure
//                                             < Fon_Alert_High_Pressure
//   Fon_Max_On_Time >= 10
//   Fon_Min_On_Time        < Fon_Max_On_Time
//   Fon_Dry_Run_Detect_Time < Fon_Max_On_Time
//   1 <= Fon_Report_Interval <= 3600
#pragma once

#include <functional>
#include <optional>
#include <string_view>

#include <fountainer/datapoints/write_set.hpp>

namespace fountainer {

// Liefert den EFFEKTIVEN numerischen Wert eines Datenpunkts fuer die
// Pruefung (geplanter Wert, sonst aktueller). nullopt = unbekannt — Regeln
// mit unbekannten Operanden werden uebersprungen (die Firmware prueft ja).
using ConstraintValueLookup =
    std::function<std::optional<double>(std::string_view name)>;

// Erster Regelverstoss als ConstraintViolation (Error.datapoint = das Feld,
// das die Firmware nennen wuerde).
[[nodiscard]] Status check_cross_constraints(const ConstraintValueLookup& value_of);

// Bequem: geplante Aenderungen + Fallback (z. B. der Manager-Cache).
[[nodiscard]] Status check_cross_constraints(const DatapointWriteSet& changes,
                                             const ConstraintValueLookup& fallback);

}  // namespace fountainer
