// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Cross-field constraints (mirror of the firmware's dp_constraints_ok).
#include "fountainer/datapoints/constraints.hpp"

#include <cmath>

namespace fountainer {

namespace {

Error violation(std::string_view field, std::string rule)
{
    return validation_error(ErrorCode::ConstraintViolation, std::move(rule),
                            std::string(field));
}

}  // namespace

// Returns the FIRST violation in a fixed order. A rule only applies if
// all its operands are known; equality is a violation.
Status check_cross_constraints(const ConstraintValueLookup& value_of)
{
    // Pressure chain: Alert_Low < Min < Max < Alert_High.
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

    // Run times: Max_On_Time has an absolute lower limit and is the upper
    // bound for Min_On_Time and Dry_Run_Detect_Time.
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

    if (const auto report = value_of("Fon_Report_Interval");
        report && (*report < 1.0 || *report > 3600.0)) {
        return fail(violation("Fon_Report_Interval",
                              "Fon_Report_Interval must be within 1..3600"));
    }
    return ok();
}

// If the name is in the WriteSet, its value applies — strings count as
// unknown, and the fallback is then NOT consulted any more.
Status check_cross_constraints(const DatapointWriteSet& changes,
                               const ConstraintValueLookup& fallback)
{
    return check_cross_constraints(
        [&](std::string_view name) -> std::optional<double> {
            const auto it = changes.values().find(std::string(name));
            if (it != changes.values().end()) return numeric_of(it->second);
            return fallback ? fallback(name) : std::nullopt;
        });
}

}  // namespace fountainer
