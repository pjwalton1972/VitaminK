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
        align = opt.read(e, 2); if (!align) align = unit; // (0 is no preference: STEINS;GATE 0 asks that way)
        if (align & (align - 1)) return err::INVALID_ARGUMENT;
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

// The small heaps that SceClib makes inside memory the program gives it. We keep the accounts on our side.
struct Mspace { u32 base, size; std::map<u32, u32> used; };
static std::map<u32, Mspace> spaces;
static u32 space_get(Env& e, u32 id, u32 align, u32 n) {
    auto it = spaces.find(id); if (it == spaces.end()) return 0;
    if (align < 16) align = 16;
    Mspace& s = it->second; if (n > s.size || align > s.size) return 0; (void)e;
    n = (std::max(n, 1u) + 15) & ~15u; u32 at = (s.base + align - 1) & ~(align - 1);
    for (auto& [a, len] : s.used) { if (u64(at) + n <= a) break; at = (std::max(at, a + len) + align - 1) & ~(align - 1); }
    if (at < s.base || u64(at) + n > u64(s.base) + s.size) return 0;
    s.used[at] = n; return at;
}
static u32 space_resize(Env& e, u32 id, u32 p, u32 align, u32 n) {
    if (!p) return space_get(e, id, align, n);
    auto it = spaces.find(id); if (it == spaces.end() || !it->second.used.count(p)) return 0;
    u32 old = it->second.used[p]; if (n && n <= old) return p;
    u32 q = space_get(e, id, align, n); if (q) { std::memmove(e.mem.host(q, old), e.mem.host(p, old), old); it->second.used.erase(p); } return q;
}

void register_system(Hle& h) {
    spaces.clear(); // (another program's)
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
    h.add(M, "sceKernelGetMemBlockInfoByAddr", +[](Env& e, u32 a, Ptr<u32> o) -> u32 {
        if (!o) return err::ILLEGAL_SIZE;
        for (auto& [id, b] : K.blocks) if (a - b.base < b.size) { const u32 v[6] = {24, b.base, b.size, (b.type >> 4 & 15) == 8 ? 0x80u : 0xD0u, 6, b.type}; for (u32 i = 0; i < 6; i++) o.write(e, v[i], i); return 0; }
        return err::ILLEGAL_BLOCK_ID; });
    // What an ordinary program is allowed on the real thing, less what it has.
    h.add(M, "sceKernelGetFreeMemorySize", +[](Env& e, Ptr<u32> p) -> u32 {
        if (!p || p.read(e) != 16) return err::ILLEGAL_SIZE;
        u32 user = 0x10000000, cdram = 0x7000000, phy = 0x1A00000; auto take = [](u32& left, u32 n) { left -= std::min(left, n); };
        for (auto& [id, b] : K.blocks) take(b.type == 0x09408060 ? cdram : b.type == 0x0D808060 || b.type == 0x0D80D060 ? phy : user, b.size);
        p.write(e, user, 1); p.write(e, cdram, 2); p.write(e, phy, 3); return 0; });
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
    // Dates in the C library's own way: nine numbers. There's no time zone, so local time is the same.
    auto broken = +[](Env& e, Ptr<u32> t, Ptr<i32> o) -> u32 { time_t s = t.read(e); tm m{}; gmtime_r(&s, &m); const int v[9] = {m.tm_sec, m.tm_min, m.tm_hour, m.tm_mday, m.tm_mon, m.tm_year, m.tm_wday, m.tm_yday, 0}; for (u32 i = 0; i < 9; i++) o.write(e, v[i], i); return 0; };
    h.add(P, "sceKernelLibcGmtime_r sceKernelLibcLocaltime_r", broken);
    h.add(P, "sceKernelLibcMktime", +[](Env& e, Ptr<i32> p, Ptr<u32> t) -> u32 { tm m{}; m.tm_sec = p.read(e); m.tm_min = p.read(e, 1); m.tm_hour = p.read(e, 2); m.tm_mday = p.read(e, 3); m.tm_mon = p.read(e, 4); m.tm_year = p.read(e, 5); time_t s = timegm(&m); if (t) t.write(e, u32(s)); return 0; });
    h.add(P, "sceKernelGetProcessParam", +[](Env& e) { return K.linker.modules.empty() ? 0u : K.linker.modules.front()->process_param; });
    h.add("SceDebugLed", "sceKernelSetGPO", +[](Env&, u32) { return 0u; }); h.add("SceDebugLed", "sceKernelGetGPI", +[](Env&) { return 0u; }); // the lights and switches on developers' machines
    h.add(P, "sceKernelCallAbortHandler", +[](Env& e, u32 how, u32) { // it's given up, and the Vita would close it
        std::string why = "The program gave up"; if (!e.vfs.not_there.empty()) why += ", after looking for " + e.vfs.not_there + ", which isn't in its folder";
        K.fault(fmt("the program is ending itself (%x)", how), e.cpu.regs()[14]); K.trouble = why + "."; return 0u; });
    h.add(L, "sceKernelGetProcessTime", +[](Env& e, Ptr<u64> p) { p.write(e, K.now()); return 0u; });
    h.add(L, "__stack_chk_fail", +[](Env&) -> u32 { throw Error("the program has written over its own stack"); });
    h.add(L, "__sce_aeabi_idiv0 __sce_aeabi_ldiv0", +[](Env& e) { return e.cpu.regs()[0]; });
    h.add(L, "sceKernelCallModuleExit", +[](Env&) { return 0u; });
    // A library that the program loads as it goes. It's started on a thread of its own, after any that it needs, and the program waits for that.
    h.add(L, "sceKernelLoadStartModule", +[](Env& e, Str path, u32 size, u32 args, u32, u32, Ptr<u32> status) -> u32 {
        std::vector<Module*> before; u32 error = 0; Module* m = e.load_module ? e.load_module(path.get(e), before, error) : nullptr; if (!m) return error ? error : 0x80010002;
        const u32 uid = m->uid = K.new_uid(); auto done = std::make_shared<bool>(false); if (status) status.write(e, 0);
        std::function<void()> next = [&k = K, uid, done] { *done = true; k.wake(uid); };
        before.insert(before.begin(), m); // (the last of them is started first)
        for (Module* x : before) if (x->start) next = [&e, x, next, own = x == m, size, args] { u32 bad = 0; Thread* t = K.create_thread(x->name, x->start, 160, 0x10000, 0, 0, bad); if (!t) { next(); return; } t->delete_on_exit = true; t->then = next; K.start_thread(*t, own ? size : 0, own ? args : 0); };
        next(); if (!*done) K.wait(uid, [done, uid](u32& r) { r = uid; return *done; });
        return uid; });
    // Only one that was loaded in that way. Its own ending runs first, likewise on a thread of its own.
    h.add(L, "sceKernelStopUnloadModule", +[](Env& e, u32 uid, u32 size, u32 args, u32, u32, Ptr<u32> status) -> u32 {
        Module* m = nullptr; if (uid) for (auto& x : K.linker.modules) if (x->uid == uid) m = x.get(); if (!m || !e.unload_module) return 0;
        if (status) status.write(e, 0); auto done = std::make_shared<bool>(false); u32 bad = 0; Thread* t = m->stop ? K.create_thread(m->name, m->stop, 160, 0x10000, 0, 0, bad) : nullptr;
        m->uid = 0; if (!t) { e.unload_module(*m); return 0; }
        t->delete_on_exit = true; t->then = [&e, m, uid, done] { *done = true; e.unload_module(*m); K.wake(uid); }; K.start_thread(*t, size, args); K.wait(uid, [done](u32& r) { r = 0; return *done; }); return 0; });
    h.add(L, "sceKernelGetModuleInfoByAddr", +[](Env& e, u32 a, Ptr<u32> o) -> u32 {
        for (auto& m : K.linker.modules) for (auto& s : m->segs) if (a - s.base < s.size) {
            if (!o) return err::ILLEGAL_SIZE;
            o.write(e, 0x1B8); // (its size, which Sony's own C library doesn't fill in when it asks)
            std::memset(e.mem.host(o.addr + 4, 0x1B4), 0, 0x1B4); std::string n = m->name.substr(0, 27); o.write(e, m->uid, 1); std::memcpy(e.mem.host(o.addr + 0x0C, 28), n.c_str(), n.size());
            o.write(e, m->start, 11); o.write(e, m->stop, 12); for (u32 i = 0; i < 4; i++) o.write(e, m->unwind[i], 14 + i);
            o.write(e, m->tls_start, 18); o.write(e, m->tls_filesz, 19); o.write(e, m->tls_memsz, 20);
            for (u32 i = 0; i < 4 && i < m->segs.size(); i++) { u32 q = 0x154 / 4 + i * 6; o.write(e, 0x18, q); o.write(e, i ? 6 : 5, q + 1); o.write(e, m->segs[i].base, q + 2); o.write(e, m->segs[i].size, q + 3); o.write(e, m->segs[i].size, q + 4); }
            return 0; }
        return 0x8002D081; });
    h.add("SceDbg", "sceDbgAssertionHandler", +[](Env& e, Str file, u32 line, u32, Str component, Str text, Args a) { e.print(fmt("%s:%u: %s: %s\n", file.get(e).c_str(), line, component.get(e).c_str(), guest_format(e, text.get(e), a).c_str())); return 0u; });
    h.add("SceCoredump", "sceCoredumpRegisterCoredumpHandler sceCoredumpUnregisterCoredumpHandler", +[](Env&) { return 0u; }); // there are no reports of crashes to add to
    h.add("SceCoredumpNounlink", "sceCoredumpWriteUserData", +[](Env&, u32, u32) { return 0u; });
    h.add("SceAppMgr", "sceAppMgrIsGameProgram", +[](Env&) { return 1u; });
    h.add("49f67fcf", "d7f0f610 f9c0f5da", +[](Env&, u32, u32, u32) { return 0u; }); // libult tells the debugger about its objects
    h.add("SceUlobjMgr", "_sceUlobjMgrRegisterLibultProtocolRevision", +[](Env&, u32) { return 0u; });
    h.add(P, "sceKernelLibcClock", +[](Env& e) { return u32(K.now()); });
    h.add("SceLibRng", "sceKernelGetRandomNumber", +[](Env& e, u32 p, u32 n) -> u32 {
        // Repeatable when time is simulated, properly random otherwise.
        static std::mt19937 seeded(1); static std::random_device real;
        u8* d = e.mem.host(p, n);
        for (u32 i = 0; i < n; i++) d[i] = u8(K.real_time ? real() : seeded());
        return 0; });

    spaces.clear();
    h.add(L, "sceClibMspaceCreate", +[](Env& e, u32 p, u32 n) -> u32 { if (!e.mem.valid(p, n) || n < 64) return 0; spaces[p] = {p + 16, n - 16, {}}; return p; });
    h.add(L, "sceClibMspaceDestroy", +[](Env&, u32 id) { spaces.erase(id); });
    h.add(L, "sceClibMspaceMalloc", +[](Env& e, u32 id, u32 n) { return space_get(e, id, 16, n); });
    h.add(L, "sceClibMspaceCalloc", +[](Env& e, u32 id, u32 a, u32 b) { if (u64(a) * b > 0x7FFFFFFF) return 0u; u32 p = space_get(e, id, 16, a * b); if (p && a && b) std::memset(e.mem.host(p, a * b), 0, a * b); return p; });
    h.add(L, "sceClibMspaceMemalign", space_get);
    h.add(L, "sceClibMspaceRealloc", +[](Env& e, u32 id, u32 p, u32 n) { return space_resize(e, id, p, 16, n); });
    h.add(L, "sceClibMspaceReallocalign", +[](Env& e, u32 id, u32 p, u32 n, u32 align) { return space_resize(e, id, p, align, n); });
    h.add(L, "sceClibMspaceFree", +[](Env&, u32 id, u32 p) { if (auto it = spaces.find(id); it != spaces.end()) it->second.used.erase(p); });
    h.add(L, "sceClibMspaceIsHeapEmpty", +[](Env&, u32 id) { auto it = spaces.find(id); return u32(it != spaces.end() && it->second.used.empty()); });
    h.add(L, "sceClibMspaceMallocUsableSize", +[](Env&, u32 p) { for (auto& [id, s] : spaces) if (auto it = s.used.find(p); it != s.used.end()) return it->second; return 0u; });
    h.add(L, "sceClibPrintf", +[](Env& e, Str f, Args a) { std::string s = guest_format(e, f.get(e), a); e.print(s); return u32(s.size()); });
    h.add(L, "sceClibSnprintf", +[](Env& e, u32 d, u32 n, Str f, Args a) { return write_out(e, d, n, guest_format(e, f.get(e), a)); });
    h.add(L, "sceClibVsnprintf", +[](Env& e, u32 d, u32 n, Str f, u32 list) { return write_out(e, d, n, guest_format(e, f.get(e), Args(e, list))); });
    h.add(L, "sceClibVprintf", +[](Env& e, Str f, u32 list) { std::string s = guest_format(e, f.get(e), Args(e, list)); e.print(s); return u32(s.size()); });
    h.add(L, "sceClibMemcpy sceClibMemcpy_safe sceClibMemmove", copy);
    h.add(L, "sceClibMemset", +[](Env& e, u32 d, u32 v, u32 n) { if (n) std::memset(e.mem.host(d, n), int(v), n); return d; });
    h.add(L, "sceClibMemcmp", +[](Env& e, u32 a, u32 b, u32 n) { return n ? i32(std::memcmp(e.mem.host(a, n), e.mem.host(b, n), n)) : 0; });
    h.add(L, "sceClibStrnlen", length);
    h.add(L, "sceClibStrcmp", +[](Env& e, u32 a, u32 b) { return compare(e, a, b, ~0u); });
    h.add(L, "sceClibStrncmp", compare);
    h.add(L, "sceClibStrchr", +[](Env& e, u32 s, u32 c) { for (;; s++) { u8 x = e.mem.read<u8>(s); if (x == u8(c)) return s; if (!x) return 0u; } });
    h.add(L, "sceClibStrrchr", +[](Env& e, u32 s, u32 c) { for (u32 r = 0;; s++) { u8 x = e.mem.read<u8>(s); if (x == u8(c)) r = s; if (!x) return r; } });
    h.add(L, "sceClibStrlcpy", +[](Env& e, u32 d, Str s, u32 n) { return write_out(e, d, n, s.get(e)); });
    h.add(L, "sceClibStrncpy", +[](Env& e, u32 d, u32 s, u32 n) { bool end = false; for (u32 i = 0; i < n; i++) { u8 c = end ? 0 : e.mem.read<u8>(s + i); end |= !c; e.mem.write<u8>(d + i, c); } return d; });
    h.add(L, "sceClibStrncat", +[](Env& e, u32 d, u32 s, u32 n) { u32 to = d; while (e.mem.read<u8>(to)) to++; for (; n; n--, to++, s++) { u8 c = e.mem.read<u8>(s); if (!c) break; e.mem.write<u8>(to, c); } e.mem.write<u8>(to, 0); return d; });
    h.add(L, "sceClibStrlcat", +[](Env& e, u32 d, Str s, u32 n) { u32 k = 0; while (k < n && e.mem.read<u8>(d + k)) k++; std::string t = s.get(e); return k + (k < n ? write_out(e, d + k, n - k, t) : u32(t.size())); });
    h.add(L, "sceClibStrstr", +[](Env& e, u32 a, Str b) { std::string t = b.get(e); size_t i = Str{a}.get(e).find(t); return i == std::string::npos ? 0u : a + u32(i); });
    h.add(L, "sceClibStrncasecmp", +[](Env& e, u32 a, u32 b, u32 n) { for (u32 i = 0; i < n; i++) { int x = std::tolower(e.mem.read<u8>(a + i)), y = std::tolower(e.mem.read<u8>(b + i)); if (x != y || !x) return i32(x - y); } return 0; });
    h.add(L, "sceClibTolower", +[](Env&, u32 c) { return c - 'A' < 26u ? c + 32 : c; });
    h.add(L, "sceClibToupper", +[](Env&, u32 c) { return c - 'a' < 26u ? c - 32 : c; });
    h.add(L, "sceClibMemchr", +[](Env& e, u32 p, u32 c, u32 n) { for (; n; n--, p++) if (e.mem.read<u8>(p) == u8(c)) return p; return 0u; });
    h.add(L, "sceClibAbort", +[](Env&) -> u32 { throw Error("the program called abort()"); });
}
