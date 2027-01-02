// SPDX-License-Identifier: GPL-3.0-or-later
// Threads and synchronisation: SceThreadmgr, and SceLibKernel's side of it.
#include "hle.h"
#include <algorithm>
#include <memory>
#define K e.kernel

static u32 get_tls(Env& e, u32 uid, u32 key) {
    Thread* t = K.thread(uid);
    return t && key < 0x200 ? t->tls_block + key * 4 : 0;
}
static u32 create_thread(Env& e, Str name, u32 entry, u32 prio, u32 stack, u32 attr, u32 affinity, u32) {
    u32 error = 0;
    Thread* t = K.create_thread(name.get(e), entry, int(prio), stack, attr, affinity, error);
    return t ? t->uid : error;
}
static u32 start_thread(Env& e, u32 uid, u32 size, u32 arg) {
    Thread* t = uid ? K.thread(uid) : nullptr;
    if (!t) return err::UNKNOWN_THREAD_ID;
    if (t->state != TState::Dormant) return err::NOT_DORMANT;
    K.start_thread(*t, size, arg);
    return 0;
}
static u32 wait_end(Env& e, u32 uid, Ptr<u32> status, u32 timeout) {
    Thread* t = uid ? K.thread(uid) : nullptr;
    if (!t || t == K.current) return err::UNKNOWN_THREAD_ID;
    if (t->state == TState::Dormant) { if (status) status.write(e, t->exit_status); return 0; }
    K.wait(uid, [&e, uid, status](u32&) {
        Thread* t = K.thread(uid);
        if (t && t->state != TState::Dormant) return false;
        if (t && status) status.write(e, t->exit_status);
        return true;
    }, timeout);
    return 0;
}
static u32 delete_thread(Env& e, u32 uid) {
    Thread* t = uid ? K.thread(uid) : nullptr;
    if (!t) return err::UNKNOWN_THREAD_ID;
    if (t->state != TState::Dormant) return err::NOT_DORMANT;
    K.delete_thread(uid); return 0;
}
static u32 thread_info(Env& e, u32 uid, u32 p) {
    Thread* t = K.thread(uid);
    if (!t) return err::UNKNOWN_THREAD_ID;
    if (e.mem.read<u32>(p) != 0x80) return err::ILLEGAL_SIZE;
    std::memset(e.mem.host(p + 4, 0x7C), 0, 0x7C);
    auto put = [&](u32 off, u32 v) { e.mem.write<u32>(p + off, v); };
    put(4, 0x10005); std::string n = t->name.substr(0, 31); std::memcpy(e.mem.host(p + 8, 32), n.c_str(), n.size() + 1);
    put(0x28, t->attr); put(0x2C, t == K.current ? 1 : t->state == TState::Ready ? 2 : t->state == TState::Waiting ? 8 : 16);
    put(0x30, t->entry); put(0x34, t->stack); put(0x38, t->stack_size); put(0x3C, t->init_priority); put(0x40, t->priority);
    put(0x44, t->affinity << 16); put(0x48, t->affinity << 16); put(0x58, t->wait_uid); put(0x5C, t->exit_status);
    e.mem.write<u64>(p + 0x60, t->clocks / Kernel::HZ_PER_US);
    return 0;
}
static u32 set_priority(Env& e, u32 uid, u32 prio) {
    Thread* t = K.thread(uid); if (!t) return err::UNKNOWN_THREAD_ID;
    t->priority = prio >= 0x10000000 ? 160 + int(prio - 0x10000100) : int(prio); return 0;
}
static constexpr u32 UNKNOWN_TIMER = 0x80028241;
static u32 delay(Env& e, u32 us) { K.sleep_until(K.now() + us); return 0; }

// Mutexes. The light ones keep their id in the first word of the program's own structure.
static u32 new_mutex(Env& e, const std::string& n, u32 attr, int count, bool light) {
    u32 id = K.new_uid();
    K.mutexes[id] = {n, (attr & 2) != 0, light, count > 0 ? K.current->uid : 0, count > 0 ? count : 0};
    return id;
}
static u32 create_mutex(Env& e, Str n, u32 attr, i32 count, u32) { return new_mutex(e, n.get(e), attr, count, false); }
static u32 create_lw(Env& e, Ptr<u32> w, Str n, u32 attr, i32 count, u32) { w.write(e, new_mutex(e, n.get(e), attr, count, true)); return 0; }
static u32 drop_mutex(Env& e, u32 id, bool light) {
    auto it = K.mutexes.find(id);
    if (it == K.mutexes.end() || it->second.light != light) return err::UNKNOWN_MUTEX_ID + (light ? 0x40 : 0);
    K.mutexes.erase(it); K.wake_deleted(id); return 0;
}
static u32 new_cond(Env& e, const std::string& n, u32 mutex, bool light) { u32 id = K.new_uid(); K.conds[id] = {n, mutex, light}; return id; }
static u32 drop_cond(Env& e, u32 id, bool light) {
    if (!K.conds.erase(id)) return err::UNKNOWN_COND_ID + (light ? 0x20 : 0);
    K.wake_deleted(id); return 0;
}

static u32 create_sema(Env& e, Str n, u32, i32 init, i32 max, u32) {
    if (init < 0 || max < init) return err::INVALID_ARGUMENT;
    u32 id = K.new_uid(); K.semas[id] = {n.get(e), init, max, init}; return id;
}
static u32 take_sema(Env& e, u32 id, i32 n, u32 timeout, bool poll) {
    auto it = K.semas.find(id); if (it == K.semas.end()) return err::UNKNOWN_SEMA_ID;
    Sema& s = it->second;
    if (n <= 0 || n > s.max) return err::INVALID_ARGUMENT;
    if (s.count >= n) { s.count -= n; return 0; }
    if (poll) return err::SEMA_ZERO;
    K.wait(id, [&s, n](u32&) { if (s.count < n) return false; s.count -= n; return true; }, timeout);
    return 0;
}
static u32 signal_sema(Env& e, u32 id, i32 n) {
    auto it = K.semas.find(id); if (it == K.semas.end()) return err::UNKNOWN_SEMA_ID;
    if (n < 0) return err::INVALID_ARGUMENT; // (0 is allowed, and does nothing)
    if (n > it->second.max - it->second.count) return err::SEMA_OVF;
    it->second.count += n; K.wake(id); return 0;
}

static bool flag_try(Env& e, EventFlag& f, u32 bits, u32 mode, Ptr<u32> out) {
    if (mode & 1 ? !(f.bits & bits) : (f.bits & bits) != bits) return false;
    if (out) out.write(e, f.bits);
    if (mode & 2) f.bits = 0; else if (mode & 4) f.bits &= ~bits;
    return true;
}
static u32 take_flag(Env& e, u32 id, u32 bits, u32 mode, Ptr<u32> out, u32 timeout, bool poll) {
    auto it = K.flags.find(id); if (it == K.flags.end()) return err::UNKNOWN_EVF_ID;
    EventFlag& f = it->second;
    if (flag_try(e, f, bits, mode, out)) return 0;
    if (poll) return err::EVF_COND;
    K.wait(id, [&e, &f, bits, mode, out](u32&) { return flag_try(e, f, bits, mode, out); }, timeout);
    return 0;
}
// "Simple events": much the same, with a number of the program's own that goes along with them.
static u32 wait_event(Env& e, u32 id, u32 bits, Ptr<u32> out, Ptr<u64> user, u32 timeout, bool poll) {
    auto it = K.flags.find(id); if (it == K.flags.end()) return err::UNKNOWN_EVF_ID;
    EventFlag& f = it->second; auto go = [&e, &f, bits, out, user](u32&) { if (!(f.bits & bits)) return false; if (out) out.write(e, f.bits); if (user) user.write(e, f.user); if (f.resets) f.bits &= ~bits; return true; };
    u32 r = 0; if (go(r)) return 0;
    if (poll) return err::EVF_COND;
    K.wait(id, go, timeout); return 0;
}
static u32 change_flag(Env& e, u32 id, u32 keep, u32 set) {
    auto it = K.flags.find(id); if (it == K.flags.end()) return err::UNKNOWN_EVF_ID;
    it->second.bits = (it->second.bits & keep) | set;
    if (set) K.wake(id);
    return 0;
}

// Message pipes: bytes in at one end, out at the other. Mode 1 is content with whatever can be moved; 0 wants the lot; 0x10 never waits.
static void stir(Env& e, u32 id) { // each side may let the other go on
    for (size_t before = ~size_t(0);;) { auto it = K.pipes.find(id); if (it == K.pipes.end() || it->second.data.size() == before) return; before = it->second.data.size(); K.wake(id); }
}
// Modes, as a real Vita has them (tests/graphics): 0 as much as there is, 1 all of it (what there is, meanwhile, is taken), 0x10 look but don't take.
static u32 pipe_move(Env& e, u32 id, u32 buf, u32 n, u32 mode, Ptr<u32> done, u32 timeout, bool send, bool wait = true) {
    if (!K.pipes.count(id)) return 0x80028221;
    if (mode & ~0x11u) return 0x80020010;
    if (n) e.mem.host(buf, n);
    auto moved = std::make_shared<u32>(0); bool look = mode & 0x10 && !send, all = mode & 1 && !look;
    auto go = [&e, id, buf, n, done, send, look, all, moved](u32& r) {
        auto it = K.pipes.find(id); if (it == K.pipes.end()) { r = err::WAIT_DELETE; return true; }
        auto& d = it->second.data; u32 k = std::min<u32>(n - *moved, u32(send ? it->second.size - d.size() : d.size())); r = 0;
        if (look) { if (k) std::memcpy(e.mem.host(buf, k), d.data(), k); return k || !n; }
        if (k) { u8* p = e.mem.host(buf + *moved, k); if (send) d.insert(d.end(), p, p + k); else { std::memcpy(p, d.data(), k); d.erase(d.begin(), d.begin() + k); } }
        *moved += k; if (done) done.write(e, *moved);
        return *moved == n || (*moved && !all);
    };
    if (!wait && all) { auto& p = K.pipes[id]; if ((send ? p.size - p.data.size() : p.data.size()) < n) return send ? 0x80028222 : 0x80028223; }
    u32 r = 0; bool ok = go(r); stir(e, id);
    if (ok) return r;
    if (!wait) return send ? 0x80028222 : 0x80028223;
    K.wait(id, go, timeout); return 0;
}

void register_threads(Hle& h) {
    const char *L = "SceLibKernel", *T = "SceThreadmgr";
    h.add(L, "sceKernelCreateThread", create_thread);
    h.add(L, "sceKernelStartThread", start_thread);
    h.add(L, "sceKernelWaitThreadEnd sceKernelWaitThreadEndCB", wait_end);
    h.add(L, "sceKernelGetThreadInfo", thread_info);
    h.add(L, "sceKernelGetThreadId", +[](Env& e) { return K.current->uid; });
    h.add(L, "sceKernelGetThreadCurrentPriority", +[](Env& e) { return u32(K.current->priority); });
    h.add(L, "sceKernelGetThreadExitStatus", +[](Env& e, u32 id, Ptr<u32> p) -> u32 {
        Thread* t = K.thread(id); if (!t) return err::UNKNOWN_THREAD_ID;
        if (t->state != TState::Dormant) return err::NOT_DORMANT;
        if (p) p.write(e, t->exit_status);
        return 0; });
    h.add(L, "sceKernelGetTLSAddr", +[](Env& e, u32 key) { return get_tls(e, 0, key); });
    h.add(T, "sceKernelGetThreadTLSAddr", get_tls);
    h.add(T, "sceKernelDeleteThread", delete_thread);
    h.add("SceThreadmgrCoredumpTime", "sceKernelExitThread", +[](Env& e, u32 s) -> u32 { K.exit_current(s, false); return 0; });
    h.add("859a24b1", "0c8a38e1", +[](Env& e, u32 s) -> u32 { K.exit_current(s, false); return 0; }); // the same two, where programs made with the first kits look for them
    h.add("859a24b1", "01414f0b", +[](Env& e) { return u32(K.current->priority); });
    h.add(T, "sceKernelExitDeleteThread", +[](Env& e, u32 s) -> u32 { K.exit_current(s, true); return 0; });
    h.add(L, "sceKernelGetLwMutexInfo", +[](Env& e, Ptr<u32> w, Ptr<u32> out) -> u32 {
        auto m = K.mutexes.find(w.read(e)); if (m == K.mutexes.end() || !m->second.light) return err::UNKNOWN_MUTEX_ID + 0x40;
        if (!out) return err::ILLEGAL_SIZE;
        std::memset(e.mem.host(out.addr + 4, 60), 0, 60); out.write(e, m->first, 1); std::memcpy(e.mem.host(out.addr + 8, 32), m->second.name.c_str(), std::min<size_t>(m->second.name.size(), 31));
        out.write(e, m->second.recursive ? 2 : 0, 10); out.write(e, w.addr, 11); out.write(e, u32(m->second.count), 13); out.write(e, m->second.owner, 14); return 0; });
    h.add(T, "sceKernelChangeThreadPriority", set_priority);
    h.add(T, "sceKernelChangeThreadPriority2", +[](Env& e, u32 uid, u32 prio) -> u32 { Thread* t = uid ? K.thread(uid) : K.current; if (!t) return err::UNKNOWN_THREAD_ID; const u32 was = u32(t->priority); if (u32 bad = set_priority(e, uid, prio)) return bad; return was; });
    // Timers, as stopwatches: how long each has been going, in microseconds. (Nothing's set off when one gets anywhere yet.)
    h.add(L, "sceKernelCreateTimer", +[](Env& e, u32, u32, u32) { u32 id = K.new_uid(); K.timers[id] = {}; return id; });
    h.add(T, "sceKernelDeleteTimer", +[](Env& e, u32 id) { return K.timers.erase(id) ? 0u : UNKNOWN_TIMER; });
    h.add(T, "sceKernelStartTimer", +[](Env& e, u32 id) -> u32 { auto t = K.timers.find(id); if (t == K.timers.end()) return UNKNOWN_TIMER; if (t->second.on) return 1; t->second = {true, t->second.so_far, K.now()}; return 0; });
    h.add(T, "sceKernelStopTimer", +[](Env& e, u32 id) -> u32 { auto t = K.timers.find(id); if (t == K.timers.end()) return UNKNOWN_TIMER; if (!t->second.on) return 1; t->second.so_far += K.now() - t->second.from; t->second.on = false; return 0; });
    h.add(T, "sceKernelGetTimerTimeWide", +[](Env& e, u32 id) -> u64 { auto t = K.timers.find(id); if (t == K.timers.end()) return u64(i64(i32(UNKNOWN_TIMER))); return t->second.so_far + (t->second.on ? K.now() - t->second.from : 0); });
    h.add(T, "sceKernelChangeThreadCpuAffinityMask", +[](Env& e, u32 id, u32 mask) -> u32 {
        Thread* t = K.thread(id); if (!t) return err::UNKNOWN_THREAD_ID;
        u32 old = t->affinity << 16; t->affinity = (mask >> 16) & 7; return old; });
    h.add(T, "sceKernelGetThreadCpuAffinityMask", +[](Env& e, u32 id) -> u32 { Thread* t = K.thread(id); return t ? t->affinity << 16 : err::UNKNOWN_THREAD_ID; });
    h.add(T, "sceKernelDelayThread sceKernelDelayThreadCB sceKernelDelayThread200 sceKernelDelayThreadCB200", delay);
    h.add(T, "sceKernelGetProcessId", +[](Env&) { return 0x10005u; });
    h.add(T, "sceKernelGetSystemTimeWide", +[](Env& e) { return K.now(); });
    h.add(T, "sceKernelCreateCallback", +[](Env& e, u32, u32, u32 f, u32 common) -> u32 { if (!f) return 0x80020001; const u32 id = K.new_uid(); K.callbacks[id] = {f, common, 0, K.current->uid}; return id; });
    h.add(T, "sceKernelDeleteCallback", +[](Env& e, u32 id) -> u32 { return K.callbacks.erase(id) ? 0u : u32(err::INVALID_UID); });
    h.add(T, "sceKernelNotifyCallback", +[](Env& e, u32 id, u32 argument) -> u32 { auto it = K.callbacks.find(id); if (it == K.callbacks.end()) return err::INVALID_UID; K.notify(it->second, argument); return 0; });
    h.add(T, "sceKernelCancelCallback", +[](Env& e, u32 id) -> u32 { auto it = K.callbacks.find(id); if (it == K.callbacks.end()) return err::INVALID_UID; it->second.times = 0; return 0; });
    h.add(T, "sceKernelGetCallbackCount", +[](Env& e, u32 id) -> u32 { auto it = K.callbacks.find(id); return it == K.callbacks.end() ? u32(err::INVALID_UID) : it->second.times; });
    h.add(L, "sceKernelBacktraceSelf sceKernelBacktrace", +[](Env&, u32, u32, u32, u32) -> u32 { return 0x80020005; }); // (for reports of a crash: none to be had)
    h.add(T, "sceKernelCheckCallback", +[](Env&) { return 0u; });

    h.add(T, "sceKernelSendSignal", +[](Env& e, u32 id) -> u32 { Thread* t = K.thread(id); if (!t) return err::UNKNOWN_THREAD_ID; if (t->signals) return 0x80028069; t->signals = 1; K.wake(id); return 0; });
    h.add(L, "sceKernelWaitSignal sceKernelWaitSignalCB", +[](Env& e, u32, u32, u32 timeout) -> u32 { Thread* t = K.current; if (t->signals) { t->signals = 0; return 0; } K.wait(t->uid, [t](u32&) { if (!t->signals) return false; t->signals = 0; return true; }, timeout); return 0; });
    h.add(L, "sceKernelRegisterThreadEventHandler", +[](Env& e, u32, u32, u32, u32, u32) { return K.new_uid(); }); h.add(T, "sceKernelUnregisterThreadEventHandler", +[](Env&, u32) { return 0u; });
    h.add(T, "sceKernelChangeThreadVfpException", +[](Env&, u32, u32) { return 0u; });
    h.add(L, "sceKernelGetThreadCpuAffinityMask2", +[](Env& e, u32 id) -> u32 { Thread* t = K.thread(id); return t ? t->affinity << 16 : err::UNKNOWN_THREAD_ID; });
    h.add(L, "sceKernelCancelEventFlag", +[](Env& e, u32 id, u32 bits, Ptr<u32> n) -> u32 { auto it = K.flags.find(id); if (it == K.flags.end()) return err::UNKNOWN_EVF_ID; u32 k = 0; for (auto& [u, t] : K.threads) k += t->state == TState::Waiting && t->wait_uid == id; it->second.bits = bits; if (n) n.write(e, k); K.wake_deleted(id, 0x80028008); return 0; });
    h.add(L, "sceKernelCreateMutex", create_mutex);
    h.add(L, "sceKernelLockMutex sceKernelLockMutexCB", +[](Env& e, u32 id, i32 n, u32 t) { return K.lock(id, n, t, false, false); });
    h.add(T, "sceKernelTryLockMutex", +[](Env& e, u32 id, i32 n) { return K.lock(id, n, 0, true, false); });
    h.add(T, "sceKernelUnlockMutex", +[](Env& e, u32 id, i32 n) { return K.unlock(id, n, false); });
    h.add(T, "sceKernelDeleteMutex", +[](Env& e, u32 id) { return drop_mutex(e, id, false); });
    h.add(L, "sceKernelCreateLwMutex", create_lw);
    h.add(L, "sceKernelLockLwMutex sceKernelLockLwMutexCB", +[](Env& e, Ptr<u32> w, i32 n, u32 t) { return K.lock(w.read(e), n, t, false, true); });
    h.add(L, "sceKernelTryLockLwMutex", +[](Env& e, Ptr<u32> w, i32 n) { return K.lock(w.read(e), n, 0, true, true); });
    h.add(L, "sceKernelUnlockLwMutex sceKernelUnlockLwMutex2", +[](Env& e, Ptr<u32> w, i32 n) { return K.unlock(w.read(e), n, true); });
    h.add(L, "sceKernelDeleteLwMutex", +[](Env& e, Ptr<u32> w) { u32 r = drop_mutex(e, w.read(e), true); if (!r) w.write(e, 0); return r; });

    h.add(L, "sceKernelCreateCond", +[](Env& e, Str n, u32, u32 m, u32) { return new_cond(e, n.get(e), m, false); });
    h.add(L, "sceKernelWaitCond sceKernelWaitCondCB", +[](Env& e, u32 id, u32 t) { return K.cond_wait(id, t, false); });
    h.add(T, "sceKernelSignalCond", +[](Env& e, u32 id) { return K.cond_signal(id, false, false); });
    h.add(T, "sceKernelSignalCondAll", +[](Env& e, u32 id) { return K.cond_signal(id, true, false); });
    h.add(T, "sceKernelDeleteCond", +[](Env& e, u32 id) { return drop_cond(e, id, false); });
    h.add(L, "sceKernelCreateLwCond", +[](Env& e, Ptr<u32> w, Str n, u32, Ptr<u32> m, u32) { w.write(e, new_cond(e, n.get(e), m.read(e), true)); return 0u; });
    h.add(L, "sceKernelWaitLwCond sceKernelWaitLwCondCB", +[](Env& e, Ptr<u32> w, u32 t) { return K.cond_wait(w.read(e), t, true); });
    h.add(L, "sceKernelSignalLwCond", +[](Env& e, Ptr<u32> w) { return K.cond_signal(w.read(e), false, true); });
    h.add(L, "sceKernelSignalLwCondAll", +[](Env& e, Ptr<u32> w) { return K.cond_signal(w.read(e), true, true); });
    h.add(L, "sceKernelDeleteLwCond", +[](Env& e, Ptr<u32> w) { return drop_cond(e, w.read(e), true); });

    h.add(L, "sceKernelCreateMsgPipe", +[](Env& e, Str n, u32, u32 attr, u32 size, u32) -> u32 { if (!size) return err::ILLEGAL_SIZE; u32 id = K.new_uid(); K.pipes[id] = {n.get(e), (size + 0xFFF) & ~0xFFFu, attr, {}}; return id; });
    h.add(T, "sceKernelDeleteMsgPipe", +[](Env& e, u32 id) -> u32 { if (!K.pipes.erase(id)) return 0x80028221; K.wake_deleted(id); return 0; });
    h.add(L, "sceKernelGetMsgPipeInfo", +[](Env& e, u32 id, u32 p) -> u32 {
        auto it = K.pipes.find(id); if (it == K.pipes.end()) return 0x80028221;
        if (!p) return 0x80020006;
        u8* b = e.mem.host(p, 0x3C); std::memset(b + 4, 0, 0x38); std::memcpy(b + 8, it->second.name.data(), std::min<size_t>(31, it->second.name.size()));
        e.mem.write<u32>(p + 4, id); e.mem.write<u32>(p + 40, it->second.attr); e.mem.write<u32>(p + 44, it->second.size); e.mem.write<u32>(p + 48, it->second.size - u32(it->second.data.size())); return 0; });
    h.add(L, "sceKernelSendMsgPipe sceKernelSendMsgPipeCB", +[](Env& e, u32 id, u32 b, u32 n, u32 m, Ptr<u32> d, u32 t) { return pipe_move(e, id, b, n, m, d, t, true); });
    h.add(L, "sceKernelReceiveMsgPipe sceKernelReceiveMsgPipeCB", +[](Env& e, u32 id, u32 b, u32 n, u32 m, Ptr<u32> d, u32 t) { return pipe_move(e, id, b, n, m, d, t, false); });
    h.add(L, "sceKernelTrySendMsgPipe", +[](Env& e, u32 id, u32 b, u32 n, u32 m, Ptr<u32> d) { return pipe_move(e, id, b, n, m, d, 0, true, false); });
    h.add(L, "sceKernelTryReceiveMsgPipe", +[](Env& e, u32 id, u32 b, u32 n, u32 m, Ptr<u32> d) { return pipe_move(e, id, b, n, m, d, 0, false, false); });
    h.add(L, "sceKernelGetSemaInfo", +[](Env& e, u32 id, Ptr<u32> p) -> u32 {
        auto it = K.semas.find(id); if (it == K.semas.end()) return err::UNKNOWN_SEMA_ID;
        std::string n = it->second.name.substr(0, 31); std::memset(e.mem.host(p.addr + 4, 0x34), 0, 0x34); p.write(e, id, 1); std::memcpy(e.mem.host(p.addr + 8, 32), n.c_str(), n.size());
        p.write(e, u32(it->second.init), 11); p.write(e, u32(it->second.count), 12); p.write(e, u32(it->second.max), 13); return 0; });
    h.add(L, "sceKernelGetEventFlagInfo", +[](Env& e, u32 id, Ptr<u32> p) -> u32 { // size, which, name, 40 how it was made, what it was made with, what it has, how many wait
        auto it = K.flags.find(id); if (it == K.flags.end()) return err::UNKNOWN_EVF_ID;
        std::string n = it->second.name.substr(0, 31); std::memset(e.mem.host(p.addr + 4, 0x34), 0, 0x34); p.write(e, id, 1); std::memcpy(e.mem.host(p.addr + 8, 32), n.c_str(), n.size()); p.write(e, it->second.bits, 12); return 0; });
    h.add(L, "sceKernelCreateSema sceKernelCreateSema_16XX", create_sema);
    h.add(L, "sceKernelWaitSema sceKernelWaitSemaCB", +[](Env& e, u32 id, i32 n, u32 t) { return take_sema(e, id, n, t, false); });
    h.add(T, "sceKernelPollSema", +[](Env& e, u32 id, i32 n) { return take_sema(e, id, n, 0, true); });
    h.add(T, "sceKernelSignalSema", signal_sema);
    h.add(T, "sceKernelOpenSema", +[](Env& e, Str n) -> u32 { const std::string s = n.get(e); for (auto& [id, x] : K.semas) if (x.name == s) return id; return err::UNKNOWN_SEMA_ID; });
    h.add(T, "sceKernelCloseMutex", +[](Env& e, u32 id) -> u32 { return K.mutexes.count(id) ? 0u : u32(err::UNKNOWN_MUTEX_ID); });
    h.add(T, "sceKernelCloseSema", +[](Env& e, u32 id) -> u32 { return K.semas.count(id) ? 0u : u32(err::UNKNOWN_SEMA_ID); });
    h.add(L, "sceKernelCancelSema", +[](Env& e, u32 id, i32 n, Ptr<u32> waited) -> u32 { // everyone who's waiting is turned away, and it's set to something (as it began, for less than 0)
        auto it = K.semas.find(id); if (it == K.semas.end()) return err::UNKNOWN_SEMA_ID; if (n > it->second.max) return err::INVALID_ARGUMENT;
        u32 many = 0; for (auto& [i, t] : K.threads) many += t->state == TState::Waiting && t->wait_uid == id; if (waited) waited.write(e, many);
        K.wake_deleted(id, 0x80028007); it->second.count = n < 0 ? it->second.init : n; return 0; });
    h.add(T, "sceKernelDeleteSema", +[](Env& e, u32 id) -> u32 { if (!K.semas.erase(id)) return err::UNKNOWN_SEMA_ID; K.wake_deleted(id); return 0; });

    h.add(L, "sceKernelCreateEventFlag", +[](Env& e, Str n, u32, u32 bits, u32) { u32 id = K.new_uid(); K.flags[id] = {n.get(e), bits}; return id; });
    h.add(L, "sceKernelWaitEventFlag sceKernelWaitEventFlagCB", +[](Env& e, u32 id, u32 b, u32 m, Ptr<u32> o, u32 t) { return take_flag(e, id, b, m, o, t, false); });
    h.add(L, "sceKernelPollEventFlag", +[](Env& e, u32 id, u32 b, u32 m, Ptr<u32> o) { return take_flag(e, id, b, m, o, 0, true); });
    h.add(L, "sceKernelCreateSimpleEvent", +[](Env& e, Str n, u32 attr, u32 bits, u32) { u32 id = K.new_uid(); K.flags[id] = {n.get(e), bits, 0, (attr & 0x100) != 0}; return id; });
    h.add(L, "sceKernelWaitEvent sceKernelWaitEventCB", +[](Env& e, u32 id, u32 b, Ptr<u32> o, Ptr<u64> u, u32 t) { return wait_event(e, id, b, o, u, t, false); });
    h.add(L, "sceKernelPollEvent", +[](Env& e, u32 id, u32 b, Ptr<u32> o, Ptr<u64> u) { return wait_event(e, id, b, o, u, 0, true); });
    h.add(T, "sceKernelSetEvent", +[](Env& e, u32 id, u32 b, u64 user) { if (auto it = K.flags.find(id); it != K.flags.end()) it->second.user = user; return change_flag(e, id, ~0u, b); });
    h.add(T, "sceKernelClearEvent", +[](Env& e, u32 id, u32 b) { return change_flag(e, id, b, 0); });
    h.add(T, "sceKernelDeleteSimpleEvent", +[](Env& e, u32 id) -> u32 { if (!K.flags.erase(id)) return err::UNKNOWN_EVF_ID; K.wake_deleted(id); return 0; });
    h.add(T, "sceKernelSetEventFlag", +[](Env& e, u32 id, u32 b) { return change_flag(e, id, ~0u, b); });
    h.add(T, "sceKernelClearEventFlag", +[](Env& e, u32 id, u32 b) { return change_flag(e, id, b, 0); });
    h.add(T, "sceKernelDeleteEventFlag", +[](Env& e, u32 id) -> u32 { if (!K.flags.erase(id)) return err::UNKNOWN_EVF_ID; K.wake_deleted(id); return 0; });
}
