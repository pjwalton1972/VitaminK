// SPDX-License-Identifier: GPL-3.0-or-later
// SceKernelForMono: what the system does for Mono, the C# in games made with Unity. Mono tidies up memory with every other thread held
// still, looking through their registers for what's still in use; and waits for faults, which it turns into exceptions of C#'s own.
// The functions have no known names. What they are is clear from how pthread.suprx and mono-vita.suprx, which come with each game, use them.
#include "hle.h"
#define K e.kernel

namespace { enum : u32 { SUSPENDED = 0x8002802D, NOT_SUSPENDED = 0x8002802E, ALREADY_WAITING = 0x80028321 }; }

// The main registers: size (0x58), ?, r0 to r15, cpsr, ?, the top of its stack, and how far down that it's used.
// The others: size (0x108), fpscr, d0 to d31.
static u32 get_registers(Env& e, u32 id, u32 main, u32 vfp) {
    Thread* t = id ? K.thread(id) : nullptr; if (!t) return err::UNKNOWN_THREAD_ID;
    if (!t->suspended) return NOT_SUSPENDED;
    const CpuContext& c = t->ctx;
    if (main) { if (e.mem.read<u32>(main) < 0x58) return err::ILLEGAL_SIZE;
        e.mem.write<u32>(main + 4, 0); for (u32 i = 0; i < 16; i++) e.mem.write<u32>(main + 8 + i * 4, c.r[i]);
        e.mem.write<u32>(main + 0x48, c.cpsr); e.mem.write<u32>(main + 0x4C, 0); e.mem.write<u32>(main + 0x50, t->stack + t->stack_size); e.mem.write<u32>(main + 0x54, c.r[13]); }
    if (vfp) { if (e.mem.read<u32>(vfp) < 0x108) return err::ILLEGAL_SIZE; e.mem.write<u32>(vfp + 4, c.fpscr); std::memcpy(e.mem.host(vfp + 8, 256), c.vfp.data(), 256); }
    return 0;
}
static u32 set_registers(Env& e, u32 id, u32 main, u32 vfp) {
    Thread* t = id ? K.thread(id) : nullptr; if (!t) return err::UNKNOWN_THREAD_ID;
    if (!t->suspended) return NOT_SUSPENDED;
    CpuContext& c = t->ctx;
    if (main) { const u32 was = c.r[15]; for (u32 i = 0; i < 15; i++) c.r[i] = e.mem.read<u32>(main + 8 + i * 4); if (const u32 to = e.mem.read<u32>(main + 0x44); to != was) c.set_pc(to); }
    if (vfp) { c.fpscr = e.mem.read<u32>(vfp + 4); std::memcpy(c.vfp.data(), e.mem.host(vfp + 8, 256), 256); }
    return 0;
}
// Given: size (0x18), then the thread. Mono looks at no more than that, so the rest (1, where it was, the address it wanted) is a guess.
static u32 wait_fault(Env& e, u32, u32 p, u32 timeout) {
    for (auto& [id, t] : K.threads) if (t->state == TState::Waiting && t->wait_uid == Kernel::FAULTS) return ALREADY_WAITING;
    auto take = [&e, p](u32& r) {
        if (K.faults.empty()) return false;
        const auto f = K.faults.front(); K.faults.erase(K.faults.begin());
        if (p) { e.mem.write<u32>(p + 4, f.thread); e.mem.write<u32>(p + 8, 1); e.mem.write<u32>(p + 12, f.pc); e.mem.write<u32>(p + 16, f.address); }
        r = 0; return true;
    };
    e.cpu.exact = true; // from now on it matters
    if (u32 r = 0; take(r)) return r;
    K.wait(Kernel::FAULTS, take, timeout); return 0;
}

void register_mono(Hle& h) {
    const char* M = "5feea076";
    h.add(M, "38839da2", +[](Env& e, u32 id) -> u32 {
        Thread* t = id ? K.thread(id) : nullptr; if (!t || t == K.current) return err::UNKNOWN_THREAD_ID;
        if (t->state == TState::Dormant) return err::DORMANT;
        if (t->suspended) return SUSPENDED;
        t->suspended = true; return 0; });
    h.add(M, "9a6d085b", +[](Env& e, u32 id) -> u32 {
        Thread* t = id ? K.thread(id) : nullptr; if (!t) return err::UNKNOWN_THREAD_ID;
        if (!t->suspended) return NOT_SUSPENDED;
        t->suspended = false; return 0; });
    h.add(M, "ad210f16", get_registers);
    h.add(M, "92a0964d", set_registers);
    h.add(M, "1becc64c", wait_fault);
}
