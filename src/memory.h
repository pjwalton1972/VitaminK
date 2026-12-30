// SPDX-License-Identifier: GPL-3.0-or-later
// The guest's 32-bit address space, as one 4 GB host reservation, so the CPU
// can reach guest memory with a single add.
#pragma once
#include "common.h"
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <vector>
#include <signal.h>

class Memory {
public:
    static constexpr u32 PAGE = 0x1000;
    struct Block { u32 base, size; std::string name; };
    struct Region { u32 begin, end; };
    static constexpr Region USER{0x81000000, 0xE0000000}, CDRAM{0x60000000, 0x70000000}, PHYCONT{0x70000000, 0x80000000};

    Memory(); ~Memory();
    Memory(const Memory&) = delete;

    u32 allocate(u32 size, const char* name, Region r = USER, u32 align = 0x10000); // 0 when full
    void map(u32 base, u32 size, const char* name);                                   // at a fixed address
    bool release(u32 base);
    const Block* find(u32 addr) const;
    bool valid(u32 addr, u32 len) const;

    // Memory whose real contents are elsewhere for now (pictures in the graphics processor). Whoever touches it, `on_guarded` hears
    // first, and has to put the contents there and take the guard off. Only whole pages can be guarded: false if there are none.
    std::function<void(u32 addr, u32 len)> on_guarded, on_release; // (the second: memory that's about to go)
    void watch();                                                  // on each thread that uses this memory, before the first guard
    bool guard(u32 addr, u32 len); void unguard(u32 addr);         // (the same address)

    u8* host(u32 addr, u32 len) const;               // checked: throws GuestFault
    u8* base() const { return base_; }
    template <class T> T read(u32 a) const { T v; std::memcpy(&v, host(a, sizeof v), sizeof v); return v; }
    template <class T> void write(u32 a, T v) { std::memcpy(host(a, sizeof v), &v, sizeof v); }
    std::string cstr(u32 addr, u32 max = 4096) const;
private:
    static void fault(int, siginfo_t*, void*); void take_off(std::map<u32, u32>::iterator it);
    bool meets_guard(u32 addr, u32 len) const { if (!guarding_.load(std::memory_order_acquire)) return false; std::lock_guard g(guard_lock_); auto it = guards_.lower_bound(addr + 1); if (it != guards_.end() && it->first < u64(addr) + len) return true; return it != guards_.begin() && (--it, it->second > addr); }
    std::map<u32, u64> guards_; std::map<u32, u32> guard_of_; std::atomic<u32> guarding_{0}; mutable std::mutex guard_lock_;  // where each starts and ends; and which address asked for it
    std::vector<std::atomic<u32>> filled_ = std::vector<std::atomic<u32>>(0x10000); // how much of each 64 KB is there, from its start: blocks begin on those
    u8* base_;
    std::map<u32, Block> blocks_;
};
