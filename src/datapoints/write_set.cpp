// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementierung von DatapointWriteSet (dynamisches Setzen, Validierung).
#include "fountainer/datapoints/write_set.hpp"

namespace fountainer {

// Dynamisches Gegenstueck zum typisierten set(): holt zur Laufzeit nach,
// was dort das Concept erzwingt (Name bekannt, schreibbar, Variante passt
// zum Wire-Typ). Der Wertebereich wird hier NICHT geprueft, das macht
// validate(). Bei Fehler bleibt das Set unveraendert; ein vorhandener
// Eintrag gleichen Namens wird ueberschrieben.
Status DatapointWriteSet::set(std::string_view name, DatapointValue value)
{
    const DatapointDescriptor* descriptor = catalog::find(name);
    if (descriptor == nullptr) {
        return fail(validation_error(ErrorCode::UnknownDatapoint,
                                     "unknown datapoint '" + std::string(name) + "'",
                                     std::string(name)));
    }
    if (!descriptor->writable()) {
        return fail(validation_error(ErrorCode::ReadOnlyDatapoint,
                                     std::string(name) + " is read-only",
                                     std::string(name)));
    }
    if (value.index() != value_index_for(descriptor->type)) {
        return fail(validation_error(ErrorCode::TypeMismatch,
                                     std::string(name) + " expects " +
                                         std::string(to_string(descriptor->type)),
                                     std::string(name)));
    }
    values_.insert_or_assign(std::string(name), std::move(value));
    return ok();
}

// Vorpruefung vor dem Senden: ein leeres Set ist ein Fehler
// (EmptySelection), danach jeder Wert gegen seinen Deskriptor in
// alphabetischer Namensreihenfolge (std::map). Der Unknown-Zweig ist reine
// Absicherung — beide set()-Varianten nehmen nur Katalognamen auf.
Status DatapointWriteSet::validate() const
{
    if (values_.empty()) {
        return fail(validation_error(ErrorCode::EmptySelection,
                                     "write set contains no datapoints"));
    }
    for (const auto& [name, value] : values_) {
        const DatapointDescriptor* descriptor = catalog::find(name);
        if (descriptor == nullptr) {
            return fail(validation_error(ErrorCode::UnknownDatapoint,
                                         "unknown datapoint '" + name + "'", name));
        }
        if (auto status = fountainer::validate(*descriptor, value); !status) {
            return status;
        }
    }
    return ok();
}

}  // namespace fountainer
