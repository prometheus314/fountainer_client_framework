// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Minimaler Kategorie-Logger (Konzept §32/§51/§52). Keine Secrets loggen!
// Die Anwendung kann die Ausgabe umleiten (set_sink) — Default ist stderr.
#pragma once

#include <functional>
#include <string>

namespace fountainer::log {

// Schweregrad eines Eintrags, aufsteigend geordnet; der Filter laesst alles
// ab dem eingestellten Level durch (Default: Info).
enum class Level { Trace, Debug, Info, Warn, Error };

// Setzt den Level-Filter nach Namen ("trace".."error", Kleinbuchstaben).
// Unbekannte Namen werden ignoriert (Level bleibt unveraendert).
void set_level(const std::string& name);
// Setzt den prozessweiten Level-Filter (atomar, von jedem Thread aus).
void set_level(Level level);

// Injizierbarer Sink (Konzept §32): erhaelt NUR Eintraege >= Level-Filter.
// nullptr stellt den stderr-Default wieder her. Der Sink wird von mehreren
// Threads gerufen und muss selbst threadsicher sein.
using Sink = std::function<void(Level, const char* category,
                                const std::string& message)>;
// Tauscht den Sink prozessweit. Ein gerade laufender Aufruf des alten Sinks
// wird noch zu Ende gefuehrt.
void set_sink(Sink sink);

// Gibt einen Eintrag an den Sink bzw. stderr. Thread-sicher; Eintraege
// unter dem Level werden verworfen.
void write(Level lvl, const char* category, const std::string& msg);

// Kurzformen von write() je Level; cat ist die Kategorie ("PROTOCOL", ...).
inline void trace(const char* cat, const std::string& m) { write(Level::Trace, cat, m); }
inline void debug(const char* cat, const std::string& m) { write(Level::Debug, cat, m); }
inline void info(const char* cat, const std::string& m)  { write(Level::Info, cat, m); }
inline void warn(const char* cat, const std::string& m)  { write(Level::Warn, cat, m); }
inline void error(const char* cat, const std::string& m) { write(Level::Error, cat, m); }

}  // namespace fountainer::log
