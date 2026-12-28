// SPDX-License-Identifier: GPL-3.0-or-later
#include "common.h"
#include <cstdarg>

Log g_log_level = Log::Warn;
std::function<void(Log, const std::string&)> g_log_sink;

std::string fmt(const char* f, ...) {
    va_list a, b; va_start(a, f); va_copy(b, a);
    int n = vsnprintf(nullptr, 0, f, a); va_end(a);
    std::string s(n > 0 ? n : 0, '\0');
    if (n > 0) vsnprintf(s.data(), n + 1, f, b);
    va_end(b); return s;
}
void logf(Log level, const char* f, ...) {
    if (level > g_log_level) return;
    char b[1024]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
    if (g_log_sink) return g_log_sink(level, b);
    static const char* tag[] = {"error", "warn ", "info ", "trace"};
    fprintf(stderr, "[%s] %s\n", tag[(int)level], b);
}
