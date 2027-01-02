// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel.h"
#include <algorithm>
#include <chrono>
#include <thread>

static u64 host_us() {
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

Kernel::Kernel(Memory& m, Cpu& c, Linker& l) : mem(m), cpu(c), linker(l), host_start_(host_us()) {
    trampoline_ = mem.allocate(0x1000, "thread return", Memory::PHYCONT);
    mem.write<u32>(trampoline_, 0xEF000000 | SVC_THREAD_RETURN);
    mem.write<u32>(trampoline_ + 4, 0xEAFFFFFE);
}
u64 Kernel::now() const { return real_time ? host_us() - host_start_ : clock_ / HZ_PER_US; }

Thread* Kernel::thread(u32 uid) {
    if (!uid) return current;
    auto it = threads.find(uid);
    return it == threads.end() ? nullptr : it->second.get();
}

Thread* Kernel::create_thread(const std::string& name, u32 entry, int prio, u32 stack, u32 attr, u32 affinity, u32& error) {
    if (!stack || stack > 0x2000000) { error = err::ILLEGAL_STACK_SIZE; return nullptr; }
    stack = (stack + 0xFFF) & ~0xFFFu;
    // 0x10000100 means "the default for this program", and nearby values are relative to it.
    if (prio >= 0x10000000) prio = 160 + (prio - 0x10000100);
    auto t = std::make_unique<Thread>();
    t->uid = new_uid(); t->name = name; t->entry = entry; t->init_priority = t->priority = prio;
    t->stack_size = stack; t->attr = attr; t->affinity = (affinity >> 16) & 7;
    if (!t->affinity) t->affinity = 7;
    t->stack = mem.allocate(stack, "stack");
    if (!t->stack) { error = err::NO_MEMORY; return nullptr; }
    const Module* mod = linker.modules.empty() ? nullptr : linker.modules.front().get();
    u32 tls_size = 0x1000 + (mod ? mod->tls_memsz : 0);
    t->tls_block = mem.allocate(tls_size, "thread storage");
    if (!t->tls_block) { mem.release(t->stack); error = err::NO_MEMORY; return nullptr; }
    if (mod && mod->tls_filesz) std::memcpy(mem.host(t->tls_block + 0x800, mod->tls_filesz), mem.host(mod->tls_start, mod->tls_filesz), mod->tls_filesz);
    return (threads[t->uid] = std::move(t)).get();
}

void Kernel::start_thread(Thread& t, u32 arg_size, u32 arg_ptr) {
    t.ctx = {}; t.priority = t.init_priority;
    // Arguments are copied onto the new thread's stack: the caller's may not last.
    u32 sp = t.stack + t.stack_size;
    if (arg_size && arg_ptr) {
        if (arg_size > t.stack_size / 2) throw GuestFault(arg_ptr, "thread arguments don't fit on its stack");
        sp = (sp - arg_size) & ~7u;
        std::memcpy(mem.host(sp, arg_size), mem.host(arg_ptr, arg_size), arg_size);
        arg_ptr = sp;
    }
    t.ctx.r[0] = arg_size; t.ctx.r[1] = arg_ptr; t.ctx.r[13] = sp; t.ctx.r[14] = trampoline_;
    t.ctx.tls = t.tls_block + 0x800;
    t.ctx.fpscr = 0x03000000; // flush-to-zero and default-NaN are on, as on the real thing
    t.ctx.set_pc(t.entry);
    t.suspended = false; t.exit_status = 0; t.last_run = 0; t.state = TState::Ready;
}

void Kernel::exit_current(u32 status, bool del) {
    Thread& t = *current;
    t.exit_status = status; t.state = TState::Dormant; t.delete_on_exit = del;
    // A thread that ends lets go of its locks. The C library's own thread exit relies on it.
    for (auto& [uid, m] : mutexes) if (m.owner == t.uid) { m.owner = 0; m.count = 0; wake(uid); }
    wake(t.uid);
    if (t.then) { auto f = std::move(t.then); t.then = nullptr; f(); }
    cpu.stop();
}
bool Kernel::delete_thread(u32 uid) {
    auto it = threads.find(uid);
    if (it == threads.end()) return false;
    mem.release(it->second->stack); mem.release(it->second->tls_block);
    threads.erase(it);
    return true;
}

// ---- Waiting

void Kernel::park(Thread& t) {
    t.state = TState::Waiting; t.wait_seq = ++seq_;
    if (&t == current) cpu.stop();
}
void Kernel::ready(Thread& t, u32 result) {
    t.state = TState::Ready; t.poll = {}; t.on_timeout = {}; t.wait_uid = 0; t.deadline = FOREVER;
    if (&t == current) cpu.regs()[0] = result; else t.ctx.r[0] = result;
}
void Kernel::wait(u32 uid, std::function<bool(u32&)> poll, u32 timeout_ptr, std::function<void()> on_timeout) {
    Thread& t = *current;
    t.wait_uid = uid; t.poll = std::move(poll); t.on_timeout = std::move(on_timeout); t.timeout_ptr = timeout_ptr;
    t.deadline = timeout_ptr ? now() + mem.read<u32>(timeout_ptr) : FOREVER;
    park(t);
}
void Kernel::rewait(Thread& t, u32 uid, std::function<bool(u32&)> poll) {
    t.wait_uid = uid; t.poll = std::move(poll); t.on_timeout = {}; t.deadline = FOREVER; t.timeout_ptr = 0;
    u32 r = 0; Thread::Before b{uid, 0, ++seq_, FOREVER, t.poll, {}};
    if (t.poll(r)) offer(t, uid, r, std::move(b)); else park(t);
}
// Light locks are only marked as free when they're let go: it isn't settled whose they are until somebody runs and takes them.
// Handing them straight to whoever waited longest can lock up programs that take two of them in different orders. But a thread that
// lets go and takes again at once mustn't keep the others out for good: on a Vita they'd be running on another core by then. So a
// waiter that was first offered it a millisecond ago or more keeps it.
void Kernel::offer(Thread& t, u32 uid, u32 result, Thread::Before&& b) {
    ready(t, result);
    if (auto it = mutexes.find(uid); &t != current && it != mutexes.end() && it->second.light && it->second.owner == t.uid) { t.given = uid; t.before = std::move(b); if (!t.offered) t.offered = now(); }
}
void Kernel::sleep_until(u64 us, u32 result) {
    Thread& t = *current;
    t.wait_uid = 0; t.poll = {}; t.timeout_ptr = 0; t.deadline = us;
    t.on_timeout = [this, &t, result] { ready(t, result); };
    park(t);
}
void Kernel::look_again(Thread& t, u64 us, std::function<bool(u32&)> poll) {
    t.deadline = now() + us;
    t.on_timeout = [this, &t, us, poll] { u32 r = 0; if (poll(r)) ready(t, r); else look_again(t, us, poll); };
}
void Kernel::poll_every(u64 us, std::function<bool(u32&)> poll) {
    Thread& t = *current; t.wait_uid = 0; t.poll = {}; t.timeout_ptr = 0;
    look_again(t, us, std::move(poll)); park(t);
}
static std::vector<Thread*> waiters(std::map<u32, std::unique_ptr<Thread>>& ts, u32 uid) {
    std::vector<Thread*> v;
    for (auto& [id, t] : ts) if (t->state == TState::Waiting && t->wait_uid == uid) v.push_back(t.get());
    std::sort(v.begin(), v.end(), [](Thread* a, Thread* b) {
        return a->priority != b->priority ? a->priority < b->priority : a->wait_seq < b->wait_seq; });
    return v;
}
void Kernel::wake(u32 uid) {
    for (Thread* t : waiters(threads, uid)) {
        u32 r = 0; Thread::Before b{uid, t->timeout_ptr, t->wait_seq, t->deadline, t->poll, t->on_timeout};
        if (t->poll && t->poll(r)) {
            if (t->timeout_ptr) { u64 n = now(); mem.write<u32>(t->timeout_ptr, u32(t->deadline > n ? t->deadline - n : 0)); }
            offer(*t, uid, r, std::move(b));
        }
    }
}
void Kernel::wake_deleted(u32 uid, u32 why) { for (Thread* t : waiters(threads, uid)) ready(*t, why); }
void Kernel::expire() {
    u64 n = now();
    for (auto& [id, t] : threads) {
        if (t->state != TState::Waiting || t->deadline > n) continue;
        if (t->timeout_ptr) mem.write<u32>(t->timeout_ptr, 0);
        if (auto f = std::move(t->on_timeout)) f(); else ready(*t, err::WAIT_TIMEOUT);
    }
}

// ---- Mutexes and conditions

u32 Kernel::lock(u32 uid, int n, u32 timeout_ptr, bool try_only, bool light) {
    u32 k = light ? 0x40 : 0;
    auto it = mutexes.find(uid);
    if (it == mutexes.end() || it->second.light != light) return err::UNKNOWN_MUTEX_ID + k;
    Mutex& m = it->second; u32 me = current->uid;
    if (n <= 0) return err::ILLEGAL_COUNT;
    if (m.owner == me) {
        if (!m.recursive) return err::MUTEX_RECURSIVE + k;
        m.count += n; return 0;
    }
    if (!m.owner) { m.owner = me; m.count = n; return 0; }
    if (Thread* t = light ? thread(m.owner) : nullptr; t && t->given == uid && t->state == TState::Ready && now() - t->offered < 1000) { // not taken up yet, so it's still anyone's
        auto b = std::move(t->before); t->given = 0; t->before = {}; t->state = TState::Waiting; t->wait_uid = b.uid; t->timeout_ptr = b.timeout_ptr; t->wait_seq = b.seq; t->deadline = b.deadline; t->poll = std::move(b.poll); t->on_timeout = std::move(b.on_timeout);
        m.owner = me; m.count = n; return 0;
    }
    if (try_only) return err::MUTEX_FAILED_TO_OWN + k;
    wait(uid, [&m, me, n](u32&) { if (m.owner) return false; m.owner = me; m.count = n; return true; }, timeout_ptr);
    return 0;
}
u32 Kernel::unlock(u32 uid, int n, bool light) {
    u32 k = light ? 0x40 : 0;
    auto it = mutexes.find(uid);
    if (it == mutexes.end() || it->second.light != light) return err::UNKNOWN_MUTEX_ID + k;
    Mutex& m = it->second;
    if (m.owner != current->uid) return err::MUTEX_NOT_OWNED + k;
    if (n <= 0 || n > m.count) return err::ILLEGAL_COUNT;
    if ((m.count -= n) == 0) { m.owner = 0; wake(uid); }
    return 0;
}
u32 Kernel::cond_wait(u32 uid, u32 timeout_ptr, bool light) {
    auto it = conds.find(uid);
    if (it == conds.end() || it->second.light != light) return err::UNKNOWN_COND_ID + (light ? 0x20 : 0);
    u32 mid = it->second.mutex; auto mi = mutexes.find(mid);
    if (mi == mutexes.end()) return err::UNKNOWN_MUTEX_ID + (light ? 0x40 : 0);
    if (mi->second.owner != current->uid) {
        const u32 why = err::MUTEX_NOT_OWNED + (light ? 0x40 : 0); if (!timeout_ptr) return why;
        // Refused at once on a Vita. But some programs (Ys: Memories of Celceta) then ask again, over and over, for as long as there's
        // nothing to do: that's a whole core kept busy. So it takes as long as they were ready to wait, up to a millisecond.
        const u64 until = now() + std::min<u64>(mem.read<u32>(timeout_ptr), 1000); Thread* t = current;
        wait(uid, [](u32&) { return false; }, 0, [this, t, why] { ready(*t, why); }); t->deadline = until; return why;
    }
    Mutex& m = mi->second; Thread* t = current; int depth = m.count;
    // Woken or timed out, the mutex has to be ours again before we carry on.
    auto reacquire = [this, t, mid, &m, depth](u32 result) {
        rewait(*t, mid, [&m, t, depth, result](u32& r) { if (m.owner) return false; m.owner = t->uid; m.count = depth; r = result; return true; });
    };
    t->signalled = false;
    wait(uid, [t, reacquire](u32&) { if (t->signalled) { t->signalled = false; reacquire(0); } return false; },
         timeout_ptr, [reacquire] { reacquire(err::WAIT_TIMEOUT); });
    m.owner = 0; m.count = 0; wake(mid);
    return 0;
}
u32 Kernel::cond_signal(u32 uid, bool all, bool light) {
    auto it = conds.find(uid);
    if (it == conds.end() || it->second.light != light) return err::UNKNOWN_COND_ID + (light ? 0x20 : 0);
    for (Thread* t : waiters(threads, uid)) {
        t->signalled = true;
        auto poll = t->poll; u32 r; poll(r); // (a copy: it replaces itself)
        if (!all) break;
    }
    return 0;
}

// ---- Scheduling

Thread* Kernel::pick(int core, const std::vector<Thread*>& taken) {
    Thread* best = nullptr;
    for (auto& [id, t] : threads) {
        if (t->state != TState::Ready || t->suspended || (t->affinity && !(t->affinity >> core & 1))) continue;
        if (std::find(taken.begin(), taken.end(), t.get()) != taken.end()) continue;
        if (!best || t->priority < best->priority || (t->priority == best->priority && t->last_run < best->last_run)) best = t.get();
    }
    return best;
}
void Kernel::run() {
    u64 round = 0;
    std::vector<Thread*> taken;
    while (stop == Stop::None) {
        if (each_round && !each_round()) { stop = Stop::Limit; break; }
        expire();
        round++; taken.clear();
        u64 longest = 0;
        for (int core = 0; core < CORES && stop == Stop::None; core++) {
            Thread* t = pick(core, taken);
            if (!t) continue;
            taken.push_back(t);
            t->last_run = round; current = t; if (t->given) { t->given = 0; t->before = {}; } t->offered = 0;
            u64 used = cpu.run(t->ctx, SLICE);
            current = nullptr; t->clocks += used; longest = std::max(longest, used);
            if (t->state == TState::Dormant && t->delete_on_exit) { taken.pop_back(); delete_thread(t->uid); }
        }
        clock_ += longest;
        if (longest || !taken.empty() || stop != Stop::None) continue;
        // Everyone's asleep: go straight to the next alarm.
        u64 next = FOREVER; bool any = false;
        for (auto& [id, t] : threads) if (t->state == TState::Waiting) { any = true; next = std::min(next, t->deadline); }
        if (next == FOREVER) { stop = any ? Stop::Deadlock : Stop::Exit; break; }
        if (real_time) {
            u64 from = host_us(), n = now(), left = next > n ? std::min<u64>(next - n, 4000) : 0, end = from + left;
            // (short naps, so that buttons, pausing and the picture are looked at in between)
            bool last = next <= n + left + awake_us;
            if (!last) std::this_thread::sleep_for(std::chrono::microseconds(left));
            else {
                if (left > awake_us) std::this_thread::sleep_for(std::chrono::microseconds(left - awake_us));
                while (host_us() < end) {
#if defined(__aarch64__)
                    asm volatile("isb"); // a short rest for the core
#endif
                }
            }
            idle_us += host_us() - from;
        }
        else clock_ = std::max(clock_, next * HZ_PER_US);
    }
}

// The thread it belongs to calls it back when it next waits in a way that allows for it. If it's waiting like that now, it's had to begin
// that wait over again, which starts with the callback.
void Kernel::notify(Callback& c, u32 argument) {
    c.times++; c.argument = argument; Thread* t = c.thread ? thread(c.thread) : nullptr;
    if (!t || t == current || t->state != TState::Waiting || !t->willing || conds.count(t->wait_uid)) return; // (conditions have let their lock go already)
    if (t->timeout_ptr) { const u64 n = now(); mem.write<u32>(t->timeout_ptr, u32(t->deadline > n ? t->deadline - n : 0)); }
    ready(*t, 0); for (u32 i = 0; i < 4; i++) t->ctx.r[i] = t->asked[i];
    t->ctx.set_pc(t->willing); t->willing = 0;
}
bool Kernel::hand_over(u32 pc, u32 address) {
    bool anyone = false; for (auto& [id, t] : threads) anyone |= t->state == TState::Waiting && t->wait_uid == FAULTS && t.get() != current;
    if (!anyone || !current) return false;
    current->suspended = true; faults.push_back({current->uid, pc, address}); cpu.stop(); wake(FAULTS); return true;
}
void Kernel::fault(const std::string& what, u32 pc) {
    if (stop == Stop::Fault) return;
    stop = Stop::Fault;
    trouble = fmt("%s, in thread \"%s\", at %s", what.c_str(), current ? current->name.c_str() : "?", linker.where(pc).c_str());
    auto& r = cpu.regs();
    logf(Log::Error, "%s, in thread \"%s\"", what.c_str(), current ? current->name.c_str() : "?");
    logf(Log::Error, "  pc %08x  %s", pc, linker.where(pc).c_str());
    logf(Log::Error, "  lr %08x  %s", r[14], linker.where(r[14]).c_str());
    // Whatever on the stack looks like the way back from a call: some are left over from earlier, but it's mostly how we got here.
    int shown = 0;
    for (u32 a = r[13] & ~3u; shown < 16 && current && a >= current->stack && a < current->stack + current->stack_size && a < r[13] + 0x1000; a += 4) {
        u32 v = mem.read<u32>(a); if (!(v & 1)) continue;
        for (auto& m : linker.modules) if (!m->segs.empty() && v - m->segs[0].base >= 4 && v - m->segs[0].base < m->segs[0].size) {
            u32 h = mem.read<u16>(v - 5), l = mem.read<u16>(v - 3);
            if (((h & 0xF800) == 0xF000 && (l & 0xC000) == 0xC000) || (l & 0xFF87) == 0x4780) { logf(Log::Error, "     %08x  %s", v, linker.where(v).c_str()); shown++; }
        }
    }
    for (int i = 0; i < 16; i += 4) logf(Log::Error, "  r%-2d %08x %08x %08x %08x", i, r[i], r[i + 1], r[i + 2], r[i + 3]);
    cpu.stop();
}
std::string Kernel::describe_threads() const {
    std::string s;
    for (auto& [id, t] : threads)
        s += fmt("  %08x %-24s ran %7llu ms prio %3d %s on %08x pc %s, from %s\n", id, t->name.c_str(), (unsigned long long)(t->clocks / HZ_PER_US / 1000), t->priority,
                 t->state == TState::Ready ? "ready  " : t->state == TState::Waiting ? "waiting" : "dormant", t->state == TState::Waiting ? t->wait_uid : 0, linker.where(t->ctx.r[15]).c_str(), linker.where(t->ctx.r[14]).c_str());
    for (auto& [id, m] : mutexes) if (m.owner) s += fmt("  %08x mutex %s is held by %08x, %d deep\n", id, m.name.c_str(), m.owner, m.count);
    return s;
}
