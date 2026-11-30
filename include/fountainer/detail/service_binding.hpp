// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Die beiden Funktionstypen, ueber die der Client seine Services
// (DatapointManager, CommandService, LogService, RawProtocol) an Session und
// IO-Thread bindet — an EINER Stelle definiert; die Services fuehren sie nur
// noch als Alias.
#pragma once

#include <functional>

#include <fountainer/protocol/dispatcher.hpp>
#include <fountainer/result.hpp>

namespace fountainer::detail {

// Bruecke zur Session: Request absetzen (laeuft auf dem IO-Thread).
using SubmitFn =
    std::function<void(protocol::RequestSpec, protocol::ResponseHandler)>;

// Synchrone Wrapper: uebergibt die Arbeit an den IO-Thread; liefert einen
// Fehler, wenn vom IO-Thread selbst gerufen (Deadlock-Schutz im Client).
using BlockingRunner = std::function<Status(std::function<void()>)>;

}  // namespace fountainer::detail
