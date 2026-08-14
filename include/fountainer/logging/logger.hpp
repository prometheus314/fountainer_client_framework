// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
//
// Minimaler Kategorie-Logger (Konzept §51/§52). Keine Secrets loggen!
#pragma once

#include <string>

namespace fountainer::log {

enum class Level { Trace, Debug, Info, Warn, Error };

void set_level(const std::string& name);   // "trace".."error"
void write(Level lvl, const char* category, const std::string& msg);

inline void trace(const char* cat, const std::string& m) { write(Level::Trace, cat, m); }
inline void debug(const char* cat, const std::string& m) { write(Level::Debug, cat, m); }
inline void info(const char* cat, const std::string& m)  { write(Level::Info, cat, m); }
inline void warn(const char* cat, const std::string& m)  { write(Level::Warn, cat, m); }
inline void error(const char* cat, const std::string& m) { write(Level::Error, cat, m); }

}  // namespace fountainer::log
