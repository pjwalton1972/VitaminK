// SPDX-License-Identifier: GPL-3.0-or-later
// Memory blocks, process services, SceClib and random numbers.
#include "hle.h"
#include <algorithm>
#include <random>
#define K e.kernel

static u32 alloc_block(Env& e, Str name, u32 type, u32 size, Ptr<u32> opt) {
    bool cdram = type == 0x09408060, phy = type == 0x0D808060 || type == 0x0D80D060;
    u32 unit = cdram ? 0x40000 : phy ? 0x100000 : 0x1000, align = unit;
    if (!size || size % unit) return err::ILLEGAL_MEMBLOCK_SIZE;
    if (opt && (opt.read(e, 1) & 4)) {
        align = opt.read(e, 2);
        if (!align || (align & (align - 1))) return err::INVALID_ARGUMENT;
    }
    std::string n = name.get(e);
    u32 base = e.mem.allocate(size, n.c_str(), cdram ? Memory::CDRAM : phy ? Memory::PHYCONT : Memory::USER, align);
    if (!base) return err::NO_MEMORY;
    u32 id = K.new_uid(); K.blocks[id] = {n, base, size, type}; return id;
}
static u32 copy(Env& e, u32 d, u32 s, u32 n) { if (n) std::memmove(e.mem.host(d, n), e.mem.host(s, n), n); return d; }
static u32 write_out(Env& e, u32 d, u32 size, const std::string& s) {
    if (d && size) { u32 n = std::min<u32>(u32(s.size()), size - 1); std::memcpy(e.mem.host(d, n + 1), s.c_str(), n); e.mem.write<u8>(d + n, 0); }
    return u32(s.size());
}
static i32 compare(Env& e, u32 a, u32 b, u32 n) {
    for (u32 i = 0; i < n; i++) { int x = e.mem.read<u8>(a + i), y = e.mem.read<u8>(b + i); if (x != y || !x) return x - y; }
    return 0;
}
static u32 length(Env& e, u32 s, u32 max) { u32 n = 0; while (n < max && e.mem.read<u8>(s + n)) n++; return n; }

void register_system(Hle& h) {
    const char *L = "SceLibKernel", *M = "SceSysmem", *P = "SceProcessmgr";
    h.add(M, "sceKernelAllocMemBlock", alloc_block);
    h.add(M, "sceKernelFreeMemBlock", +[](Env& e, u32 id) -> u32 {
        auto it = K.blocks.find(id); if (it == K.blocks.end()) return err::INVALID_UID;
        e.mem.release(it->second.base); K.blocks.erase(it); return 0; });
    h.add(M, "sceKernelGetMemBlockBase", +[](Env& e, u32 id, Ptr<u32> p) -> u32 {
        auto it = K.blocks.find(id); if (it == K.blocks.end()) return err::INVALID_UID;
        p.write(e, it->second.base); return 0; });
    h.add(M, "sceKernelFindMemBlockByAddr", +[](Env& e, u32 a, u32) -> u32 {
        for (auto& [id, b] : K.blocks) if (a - b.base < b.size) return id;
        return err::ILLEGAL_BLOCK_ID; });
    h.add(M, "sceKernelGetModel sceKernelGetModelForCDialog", +[](Env&) { return 0x10000u; });
    h.add(M, "sceKernelIsPSVitaTV", +[](Env&) { return 0u; });

    h.add(L, "sceKernelExitProcess", +[](Env& e, u32 code) -> u32 { K.exit_code = code; K.stop = Kernel::Stop::Exit; e.cpu.stop(); return 0; });
    h.add(L, "sceKernelGetProcessTimeWide", +[](Env& e) { return K.now(); });
    h.add(L, "sceKernelGetProcessTimeLow", +[](Env& e) { return u32(K.now()); });
    h.add(P, "sceKernelPowerTick sceKernelPowerLock sceKernelPowerUnlock", +[](Env&) { return 0u; });
    h.add(P, "sceKernelGetStdin", +[](Env&) { return 0u; });
    h.add(P, "sceKernelGetStdout", +[](Env&) { return 1u; });
    h.add(P, "sceKernelGetStderr", +[](Env&) { return 2u; });
    h.add(P, "sceKernelLibcGettimeofday", +[](Env& e, Ptr<u32> tv, Ptr<u32> tz) -> u32 {
        u64 t = e.unix_us();
        if (tv) { tv.write(e, u32(t / 1000000)); tv.write(e, u32(t % 1000000), 1); }
        if (tz) { tz.write(e, 0); tz.write(e, 0, 1); }
        return 0; });
    h.add(P, "sceKernelLibcTime", +[](Env& e, Ptr<u32> p) { u32 t = u32(e.unix_us() / 1000000); if (p) p.write(e, t); return t; });
    h.add(P, "sceKernelLibcClock", +[](Env& e) { return u32(K.now()); });
    h.add("SceLibRng", "sceKernelGetRandomNumber", +[](Env& e, u32 p, u32 n) -> u32 {
        // Repeatable when time is simulated, properly random otherwise.
        static std::mt19937 seeded(1); static std::random_device real;
        u8* d = e.mem.host(p, n);
        for (u32 i = 0; i < n; i++) d[i] = u8(K.real_time ? real() : seeded());
        return 0; });

    h.add(L, "sceClibPrintf", +[](Env& e, Str f, Args a) { std::string s = guest_format(e, f.get(e), a); e.print(s); return u32(s.size()); });
    h.add(L, "sceClibSnprintf", +[](Env& e, u32 d, u32 n, Str f, Args a) { return write_out(e, d, n, guest_format(e, f.get(e), a)); });
    h.add(L, "sceClibMemcpy sceClibMemcpy_safe sceClibMemmove", copy);
    h.add(L, "sceClibMemset", +[](Env& e, u32 d, u32 v, u32 n) { if (n) std::memset(e.mem.host(d, n), int(v), n); return d; });
    h.add(L, "sceClibMemcmp", +[](Env& e, u32 a, u32 b, u32 n) { return n ? i32(std::memcmp(e.mem.host(a, n), e.mem.host(b, n), n)) : 0; });
    h.add(L, "sceClibStrnlen", length);
    h.add(L, "sceClibStrcmp", +[](Env& e, u32 a, u32 b) { return compare(e, a, b, ~0u); });
    h.add(L, "sceClibStrncmp", compare);
    h.add(L, "sceClibStrchr", +[](Env& e, u32 s, u32 c) { for (;; s++) { u8 x = e.mem.read<u8>(s); if (x == u8(c)) return s; if (!x) return 0u; } });
    h.add(L, "sceClibStrrchr", +[](Env& e, u32 s, u32 c) { for (u32 r = 0;; s++) { u8 x = e.mem.read<u8>(s); if (x == u8(c)) r = s; if (!x) return r; } });
    h.add(L, "sceClibStrlcpy", +[](Env& e, u32 d, Str s, u32 n) { return write_out(e, d, n, s.get(e)); });
    h.add(L, "sceClibAbort", +[](Env&) -> u32 { throw Error("the program called abort()"); });
}
