// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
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
    Status set(std::string_view name, DatapointValue value);

    [[nodiscard]] bool empty() const noexcept { return values_.empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return values_.size(); }
    void clear() { values_.clear(); }

    [[nodiscard]] const std::map<std::string, DatapointValue>& values() const noexcept
    {
        return values_;
    }

    // Alle Werte gegen die Katalog-Constraints pruefen (Typ, min/max,
    // Stringlaenge). Erster Fehler gewinnt.
    [[nodiscard]] Status validate() const;

private:
    std::map<std::string, DatapointValue> values_;
};

}  // namespace fountainer
