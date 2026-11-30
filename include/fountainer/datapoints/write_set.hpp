// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Batch-Write (Konzept §11.3). Entspricht der atomaren Semantik von
// dp_write_batch() der Firmware: ENTWEDER alle Punkte werden angewandt ODER
// keiner (errors nennt die Verweigerer).
#pragma once

#include <map>
#include <string>

#include <fountainer/datapoints/catalog.hpp>
#include <fountainer/datapoints/codec.hpp>

namespace fountainer {

// Sammlung geplanter Schreibwerte (Wire-Name -> Wert, je Punkt ein Wert;
// erneutes set() ersetzt). Reiner Wertetyp ohne Netzwerkzugriff — gesendet
// wird ueber DatapointManager::write()/async_write().
class DatapointWriteSet {
public:
    // Typisiert: nur schreibbare Datenpunkte, Werttyp wird erzwungen.
    template <WritableDatapoint DP>
    DatapointWriteSet& set(const DP& datapoint, typename DP::value_type value)
    {
        auto boxed = make_value(catalog::at(datapoint), std::move(value));
        // Typfehler sind hier durch das Concept ausgeschlossen.
        values_.insert_or_assign(std::string(datapoint.name), std::move(*boxed));
        return *this;
    }

    // Dynamisch (Tools/GUI): validiert Name, Schreibbarkeit und Typ.
    // Fehler: UnknownDatapoint, ReadOnlyDatapoint, TypeMismatch; das Set
    // bleibt dann unveraendert. Wertebereiche prueft erst validate().
    Status set(std::string_view name, DatapointValue value);

    // true, wenn kein Datenpunkt vorgemerkt ist.
    [[nodiscard]] bool empty() const noexcept { return values_.empty(); }
    // Anzahl der vorgemerkten Datenpunkte.
    [[nodiscard]] std::size_t size() const noexcept { return values_.size(); }
    // Entfernt alle vorgemerkten Werte.
    void clear() { values_.clear(); }

    // Vorgemerkte Werte, nach Wire-Namen sortiert.
    [[nodiscard]] const std::map<std::string, DatapointValue>& values() const noexcept
    {
        return values_;
    }

    // Alle Werte gegen die Katalog-Constraints pruefen (Typ, min/max,
    // Stringlaenge). Erster Fehler gewinnt.
    // Ein leeres Set ist ebenfalls ein Fehler (EmptySelection). Cross-
    // Field-Regeln prueft check_cross_constraints(), nicht diese Methode.
    [[nodiscard]] Status validate() const;

private:
    std::map<std::string, DatapointValue> values_;
};

}  // namespace fountainer
