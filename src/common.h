// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

using u8 = uint8_t; using u16 = uint16_t; using u32 = uint32_t; using u64 = uint64_t;
using i8 = int8_t; using i16 = int16_t; using i32 = int32_t; using i64 = int64_t;
using Bytes = std::vector<u8>;

struct Error : std::runtime_error { using std::runtime_error::runtime_error; };
// A guest access to memory that isn't there. Thrown by HLE code, never through JIT frames.
struct GuestFault : Error { u32 addr; GuestFault(u32 a, const std::string& m) : Error(m), addr(a) {} };

std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));

enum class Log { Error, Warn, Info, Trace };
extern Log g_log_level;
extern std::function<void(Log, const std::string&)> g_log_sink; // instead of stderr, if set
void logf(Log level, const char* f, ...) __attribute__((format(printf, 2, 3)));

// Bounds-checked little-endian reads out of files we don't trust.
template <class T> T rd(const u8* d, size_t size, size_t off) {
    if (off > size || size - off < sizeof(T)) throw Error("file is truncated");
    T v; std::memcpy(&v, d + off, sizeof v); return v;
}
template <class T> T rd(const Bytes& b, size_t off) { return rd<T>(b.data(), b.size(), off); }
