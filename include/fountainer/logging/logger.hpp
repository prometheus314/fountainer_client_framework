// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Minimaler Kategorie-Logger (Konzept §32/§51/§52). Keine Secrets loggen!
// Die Anwendung kann die Ausgabe umleiten (set_sink) — Default ist stderr.
#pragma once

#include <functional>
#include <string>

namespace fountainer::log {

enum class Level { Trace, Debug, Info, Warn, Error };

void set_level(const std::string& name);   // "trace".."error"
void set_level(Level level);

// Injizierbarer Sink (Konzept §32): erhaelt NUR Eintraege >= Level-Filter.
// nullptr stellt den stderr-Default wieder her. Der Sink wird von mehreren
// Threads gerufen und muss selbst threadsicher sein.
using Sink = std::function<void(Level, const char* category,
                                const std::string& message)>;
void set_sink(Sink sink);

void write(Level lvl, const char* category, const std::string& msg);

inline void trace(const char* cat, const std::string& m) { write(Level::Trace, cat, m); }
inline void debug(const char* cat, const std::string& m) { write(Level::Debug, cat, m); }
inline void info(const char* cat, const std::string& m)  { write(Level::Info, cat, m); }
inline void warn(const char* cat, const std::string& m)  { write(Level::Warn, cat, m); }
inline void error(const char* cat, const std::string& m) { write(Level::Error, cat, m); }

}  // namespace fountainer::log
