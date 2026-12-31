// SPDX-License-Identifier: GPL-3.0-or-later
// Fibres: several strands of work that take turns on one thread, each with its own stack. All of a fibre's registers are
// put away when it stops and brought back when it goes on, in the middle of the call that stopped it.
#include "hle.h"
#include <cstring>
#define K e.kernel

namespace {
enum : u32 { IS_NULL = 0x80590001, BAD_ALIGNMENT = 0x80590002, BAD_RANGE = 0x80590003, INVALID = 0x80590004, NOT_ALLOWED = 0x80590005, BAD_STATE = 0x80590006 };
struct Saved { std::array<u32, 16> r{}; std::array<u32, 64> vfp{}; u32 out = 0; };
struct Fiber { std::string name; u32 entry = 0, arg = 0, stack = 0, size = 0; bool started = false, running = false; Saved at; };
struct Thread_ { u32 current = 0; Saved at; };
struct Fibers { std::map<u32, Fiber> all; std::map<u32, Thread_> threads; };
Fibers& fibers(Env& e) { if (!e.fibers) e.fibers = std::make_shared<Fibers>(); return *std::static_pointer_cast<Fibers>(e.fibers); }

void put_away(Env& e, Saved& s, u32 out) { s.r = e.cpu.regs(); s.vfp = e.cpu.vfp(); s.out = out; }
// Each of these returns what's to go in r0. The call then ends with "bx lr", which is what carries on wherever it's got to.
u32 bring_back(Env& e, Saved& s, u32 value) { u32 pc = e.cpu.regs()[15]; e.cpu.regs() = s.r; e.cpu.regs()[15] = pc; e.cpu.vfp() = s.vfp; if (s.out) e.mem.write<u32>(s.out, value); return 0; }
u32 enter(Env& e, u32 id, u32 arg) {
    // One without a stack uses that of the thread it's on, from where the thread left off. It has nowhere to keep its place, so it
    // begins again each time. (libult has one for each of its workers: whatever finishes goes back to it to find more to do.)
    Fiber& f = fibers(e).all[id]; Thread_& t = fibers(e).threads[K.current->uid]; t.current = id; f.running = true;
    if (f.started && f.stack) return bring_back(e, f.at, arg);
    f.started = true; auto& r = e.cpu.regs(); r[13] = (f.stack ? f.stack + f.size : t.at.r[13]) & ~7u; r[14] = f.entry; r[1] = arg; r[11] = 0; return f.arg;
}
u32 check(Env& e, u32 id) {
    if (!id) return IS_NULL;
    if (id & 7) return BAD_ALIGNMENT;
    auto it = fibers(e).all.find(id); if (it == fibers(e).all.end()) return INVALID;
    return it->second.running ? u32(BAD_STATE) : 0u;
}
u32 run(Env& e, u32 id, u32 arg, u32 out) {
    if (u32 bad = check(e, id)) return bad;
    Thread_& t = fibers(e).threads[K.current->uid]; if (t.current) return NOT_ALLOWED;
    put_away(e, t.at, out); return enter(e, id, arg);
}
u32 change(Env& e, u32 id, u32 arg, u32 out) {
    if (u32 bad = check(e, id)) return bad;
    Thread_& t = fibers(e).threads[K.current->uid]; if (!t.current) return NOT_ALLOWED;
    Fiber& f = fibers(e).all[t.current]; put_away(e, f.at, out); f.running = false; return enter(e, id, arg);
}
u32 go_back(Env& e, u32 arg, u32 out) {
    Thread_& t = fibers(e).threads[K.current->uid]; if (!t.current) return NOT_ALLOWED;
    Fiber& f = fibers(e).all[t.current]; put_away(e, f.at, out); f.running = false; t.current = 0; return bring_back(e, t.at, arg);
}
u32 create(Env& e, u32 id, Str name, u32 entry, u32 arg, u32 stack, u32 size, u32, u32) {
    if (!id || !entry) return IS_NULL;
    if (id & 7 || stack & 7) return BAD_ALIGNMENT;
    if (stack && size < 512) return BAD_RANGE;
    Fiber f; f.name = name.get(e); f.entry = entry; f.arg = arg; f.stack = stack; f.size = stack ? size : 0; fibers(e).all[id] = f; return 0;
}
}

void register_fibers(Hle& h) {
    const char* L = "SceFiber";
    h.add(L, "_sceFiberInitializeImpl _sceFiberInitializeWithInternalOptionImpl", create);
    h.add(L, "sceFiberRun", run); h.add(L, "sceFiberSwitch", change); h.add(L, "sceFiberReturnToThread", go_back);
    h.add(L, "_sceFiberAttachContextAndSwitch", +[](Env& e, u32 id, u32 stack, u32 size, u32 arg, u32 out) -> u32 { // for a fibre that was made without a stack
        auto it = fibers(e).all.find(id); if (it == fibers(e).all.end()) return id ? INVALID : IS_NULL;
        if (it->second.stack) return BAD_STATE;
        if (!stack || size < 512) return BAD_RANGE;
        it->second.stack = stack; it->second.size = size; it->second.started = false; return change(e, id, arg, out); });
    h.add(L, "sceFiberFinalize", +[](Env& e, u32 id) -> u32 { auto it = fibers(e).all.find(id); if (it == fibers(e).all.end()) return id ? INVALID : IS_NULL; if (it->second.running) return BAD_STATE; fibers(e).all.erase(it); return 0; });
    h.add(L, "sceFiberGetSelf", +[](Env& e, Ptr<u32> out) -> u32 { if (!out) return IS_NULL; u32 id = fibers(e).threads[K.current->uid].current; if (!id) return NOT_ALLOWED; out.write(e, id); return 0; });
    h.add(L, "sceFiberOptParamInitialize", +[](Env& e, u32 p) -> u32 { if (!p) return IS_NULL; std::memset(e.mem.host(p, 128), 0, 128); return 0; });
    h.add(L, "sceFiberGetInfo", +[](Env& e, u32 id, Ptr<u32> o) -> u32 {
        auto it = fibers(e).all.find(id); if (it == fibers(e).all.end()) return id ? INVALID : IS_NULL;
        if (!o) return IS_NULL;
        Fiber& f = it->second; o.write(e, f.entry); o.write(e, f.arg, 1); o.write(e, f.stack, 2); o.write(e, f.size, 3); std::memset(e.mem.host(o.addr + 16, 32), 0, 32); std::memcpy(e.mem.host(o.addr + 16, 32), f.name.c_str(), std::min<size_t>(f.name.size(), 31)); return 0; });
    h.add("ScePerf", "_sceRazorCpuWriteFiberUltPkt", +[](Env&, u32, u32) { return 0u; });
}
