// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Minimal category logger (concept §32/§51/§52). Do not log secrets!
// The application can redirect the output (set_sink) — the default is stderr.
#pragma once

#include <functional>
#include <string>

namespace fountainer::log {

// The filter passes everything from the configured level up (default: Info).
enum class Level { Trace, Debug, Info, Warn, Error };

// "trace".."error" in lower case; unknown names are ignored.
void set_level(const std::string& name);
void set_level(Level level);

// Receives ONLY entries >= the level filter; nullptr restores stderr.
// Called from several threads and must itself be thread-safe.
using Sink = std::function<void(Level, const char* category,
                                const std::string& message)>;
void set_sink(Sink sink);

// Thread-safe.
void write(Level lvl, const char* category, const std::string& msg);

inline void trace(const char* cat, const std::string& m) { write(Level::Trace, cat, m); }
inline void debug(const char* cat, const std::string& m) { write(Level::Debug, cat, m); }
inline void info(const char* cat, const std::string& m)  { write(Level::Info, cat, m); }
inline void warn(const char* cat, const std::string& m)  { write(Level::Warn, cat, m); }
inline void error(const char* cat, const std::string& m) { write(Level::Error, cat, m); }

}  // namespace fountainer::log
