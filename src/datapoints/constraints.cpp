// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Cross-Field-Constraints (Spiegel von dp_constraints_ok der Firmware).
#include "fountainer/datapoints/constraints.hpp"

#include <cmath>

namespace fountainer {

namespace {

// ConstraintViolation mit der verletzten Regel als Meldung; field ist der
// Datenpunkt, den auch die Firmware als Verursacher nennen wuerde.
Error violation(std::string_view field, std::string rule)
{
    return validation_error(ErrorCode::ConstraintViolation, std::move(rule),
                            std::string(field));
}

}  // namespace

// Prueft die Regeln in fester Reihenfolge und liefert den ERSTEN Verstoss.
// Eine Regel greift nur, wenn alle ihre Operanden bekannt sind; die
// Vergleiche sind als !(a < b) formuliert, Gleichheit ist also ein
// Verstoss. value_of muss aufrufbar sein (kein leeres std::function).
Status check_cross_constraints(const ConstraintValueLookup& value_of)
{
    // Druckkette: Alert_Low < Min < Max < Alert_High.
    const auto alert_low = value_of("Fon_Alert_Low_Pressure");
    const auto min_pressure = value_of("Fon_Min_Pressure");
    const auto max_pressure = value_of("Fon_Max_Pressure");
    const auto alert_high = value_of("Fon_Alert_High_Pressure");

    if (min_pressure && max_pressure && !(*min_pressure < *max_pressure)) {
        return fail(violation("Fon_Max_Pressure",
                              "Fon_Min_Pressure must be < Fon_Max_Pressure"));
    }
    if (max_pressure && alert_high && !(*max_pressure < *alert_high)) {
        return fail(violation(
            "Fon_Alert_High_Pressure",
            "Fon_Max_Pressure must be < Fon_Alert_High_Pressure"));
    }
    if (alert_low && min_pressure && !(*alert_low < *min_pressure)) {
        return fail(violation(
            "Fon_Alert_Low_Pressure",
            "Fon_Alert_Low_Pressure must be < Fon_Min_Pressure"));
    }

    // Laufzeiten: Max_On_Time hat eine absolute Untergrenze und ist obere
    // Schranke fuer Min_On_Time und Dry_Run_Detect_Time.
    const auto max_on = value_of("Fon_Max_On_Time");
    if (max_on && *max_on < 10.0) {
        return fail(violation("Fon_Max_On_Time", "Fon_Max_On_Time must be >= 10"));
    }
    if (const auto min_on = value_of("Fon_Min_On_Time");
        min_on && max_on && !(*min_on < *max_on)) {
        return fail(violation("Fon_Min_On_Time",
                              "Fon_Min_On_Time must be < Fon_Max_On_Time"));
    }
    if (const auto dry_run = value_of("Fon_Dry_Run_Detect_Time");
        dry_run && max_on && !(*dry_run < *max_on)) {
        return fail(
            violation("Fon_Dry_Run_Detect_Time",
                      "Fon_Dry_Run_Detect_Time must be < Fon_Max_On_Time"));
    }

    // Report-Intervall: einfacher Bereich, Grenzen eingeschlossen.
    if (const auto report = value_of("Fon_Report_Interval");
        report && (*report < 1.0 || *report > 3600.0)) {
        return fail(violation("Fon_Report_Interval",
                              "Fon_Report_Interval must be within 1..3600"));
    }
    return ok();
}

// Setzt einen Lookup vor die Regelpruefung: steht der Name im WriteSet,
// gilt dessen Wert (Strings zaehlen als unbekannt, der Fallback wird dann
// NICHT mehr gefragt); sonst der Fallback, und ohne Fallback "unbekannt".
Status check_cross_constraints(const DatapointWriteSet& changes,
                               const ConstraintValueLookup& fallback)
{
    return check_cross_constraints(
        // Lookup: WriteSet zuerst, sonst der Fallback.
        [&](std::string_view name) -> std::optional<double> {
            const auto it = changes.values().find(std::string(name));
            if (it != changes.values().end()) return numeric_of(it->second);
            return fallback ? fallback(name) : std::nullopt;
        });
}

}  // namespace fountainer
