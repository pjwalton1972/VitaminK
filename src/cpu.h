// SPDX-License-Identifier: GPL-3.0-or-later
// The ARMv7 CPU. Everything else sees only this interface, so the recompiler
// behind it can be swapped.
#pragma once
#include "memory.h"
#include <array>
#include <functional>
#include <memory>

struct CpuContext {
    std::array<u32, 16> r{};
    std::array<u32, 64> vfp{};       // s0-s31, then d16-d31
    u32 cpsr = 0x10, fpscr = 0, tls = 0;
    void set_pc(u32 a) { cpsr = (cpsr & ~0x20u) | ((a & 1) << 5); r[15] = a & ~1u; }
};

class Cpu {
public:
    explicit Cpu(Memory& mem);
    ~Cpu();
    // Runs `ctx` for about `ticks` instructions, or until stop(). Returns the ticks used.
    u64 run(CpuContext& ctx, u64 ticks);
    void stop();                          // from inside on_svc: return after this call
    void invalidate(u32 addr, u32 size);
    std::array<u32, 16>& regs();          // live registers, inside on_svc
    std::array<u32, 64>& vfp();

    std::function<void(u32 number)> on_svc;
    std::function<void(u32 pc, const std::string& what, const u32* address)> on_fault; // (the address, if it's for one that couldn't be read or written)
    bool exact = false;                   // from the next run on, a fault says just which instruction it was. It's slower
private:
    struct Impl; std::unique_ptr<Impl> p;
};
