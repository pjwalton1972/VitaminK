// SPDX-License-Identifier: GPL-3.0-or-later
// The guest's 32-bit address space, as one 4 GB host reservation, so the CPU
// can reach guest memory with a single add.
#pragma once
#include "common.h"
#include <map>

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

    u8* host(u32 addr, u32 len) const;               // checked: throws GuestFault
    u8* base() const { return base_; }
    template <class T> T read(u32 a) const { T v; std::memcpy(&v, host(a, sizeof v), sizeof v); return v; }
    template <class T> void write(u32 a, T v) { std::memcpy(host(a, sizeof v), &v, sizeof v); }
    std::string cstr(u32 addr, u32 max = 4096) const;
private:
    u8* base_;
    std::map<u32, Block> blocks_;
};
