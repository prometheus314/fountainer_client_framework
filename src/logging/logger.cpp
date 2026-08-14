// Copyright (c) 2026 Melowsyne Unipessoal Lda, All Rights Reserved.
#include "fountainer/logging/logger.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>

namespace fountainer::log {

namespace {
Level g_level = Level::Info;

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
}  // namespace

void set_level(const std::string& name)
{
    if (name == "trace") g_level = Level::Trace;
    else if (name == "debug") g_level = Level::Debug;
    else if (name == "info") g_level = Level::Info;
    else if (name == "warn") g_level = Level::Warn;
    else if (name == "error") g_level = Level::Error;
}

void write(Level lvl, const char* category, const std::string& msg)
{
    if (lvl < g_level) return;
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    localtime_r(&t, &tm);
    char ts[20];
    std::strftime(ts, sizeof ts, "%H:%M:%S", &tm);
    std::fprintf(stderr, "[%s] [%s] %-10s %s\n", ts, level_tag(lvl), category,
                 msg.c_str());
}

}  // namespace fountainer::log
