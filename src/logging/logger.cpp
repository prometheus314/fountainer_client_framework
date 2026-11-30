// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Melowsyne Unipessoal Lda
// Author: Sascha G. Eurich <se@melowsyne.com>
//
// Implementierung des Kategorie-Loggers (Level-Filter, austauschbarer Sink).
#include "fountainer/logging/logger.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <memory>
#include <mutex>

namespace fountainer::log {

namespace {
// Globaler Level-Filter; atomar, damit write() ihn ohne Lock lesen kann.
std::atomic<Level> g_level{Level::Info};

// Der Mutex schuetzt nur das Kopieren des shared_ptr; der Sink selbst wird
// ausserhalb des Locks gerufen und bleibt am Leben, auch wenn set_sink()
// waehrenddessen tauscht.
std::mutex g_sink_mutex;
std::shared_ptr<const Sink> g_sink;

// Fuenf Zeichen breites Kuerzel (mit Leerzeichen aufgefuellt), damit die
// Spalten der stderr-Ausgabe untereinander stehen.
const char* level_tag(Level l)
{
    switch (l) {
        case Level::Trace: return "TRACE";
        case Level::Debug: return "DEBUG";
        case Level::Info:  return "INFO ";
        case Level::Warn:  return "WARN ";
        case Level::Error: return "ERROR";
    }
    return "?";
}

// Default-Ausgabe ohne Sink: "[HH:MM:SS] [LEVEL] KATEGORIE Text" in lokaler
// Zeit. Ein einzelner fprintf-Aufruf pro Zeile, damit sich Zeilen
// verschiedener Threads nicht mischen (stdio sperrt den Stream je Aufruf).
void write_stderr(Level lvl, const char* category, const std::string& msg)
{
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    localtime_r(&t, &tm);
    char ts[20];
    std::strftime(ts, sizeof ts, "%H:%M:%S", &tm);
    std::fprintf(stderr, "[%s] [%s] %-10s %s\n", ts, level_tag(lvl), category,
                 msg.c_str());
}
}  // namespace

// Setzt den Level nach Namen (nur Kleinbuchstaben). Kein else-Zweig: ein
// unbekannter Name laesst den bisherigen Level stehen.
void set_level(const std::string& name)
{
    if (name == "trace") g_level = Level::Trace;
    else if (name == "debug") g_level = Level::Debug;
    else if (name == "info") g_level = Level::Info;
    else if (name == "warn") g_level = Level::Warn;
    else if (name == "error") g_level = Level::Error;
}

// Atomare Zuweisung; wirkt sofort fuer alle Threads.
void set_level(Level level) { g_level = level; }

// Tauscht den Sink unter g_sink_mutex. Der Sink wird in einen
// shared_ptr<const Sink> verpackt, damit ein gerade laufender write() seine
// Kopie zu Ende benutzen kann; ein leerer Sink setzt auf stderr zurueck.
void set_sink(Sink sink)
{
    std::lock_guard lock(g_sink_mutex);
    g_sink = sink ? std::make_shared<const Sink>(std::move(sink)) : nullptr;
}

// Zentrale Ausgabe aller Logzeilen: erst der Level-Filter (ohne Lock),
// dann den aktuellen Sink unter dem Mutex kopieren und ausserhalb des Locks
// rufen. Ohne Sink geht die Zeile nach stderr.
void write(Level lvl, const char* category, const std::string& msg)
{
    if (lvl < g_level.load(std::memory_order_relaxed)) return;

    std::shared_ptr<const Sink> sink;
    {
        std::lock_guard lock(g_sink_mutex);
        sink = g_sink;
    }
    if (sink) {
        (*sink)(lvl, category, msg);
        return;
    }
    write_stderr(lvl, category, msg);
}

}  // namespace fountainer::log
