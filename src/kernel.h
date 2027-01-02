// SPDX-License-Identifier: GPL-3.0-or-later
// Threads, scheduling and synchronisation.
//
// The Vita gives applications three CPU cores. We run them in turn on one host
// thread, a short slice each: a program that spins on one core waiting for
// another still gets somewhere, and every run can be repeated exactly.
// System calls never block the host; they park the guest thread instead.
#pragma once
#include "cpu.h"
#include "module.h"
#include <list>

namespace err {
enum : u32 {
    INVALID_ARGUMENT = 0x80020005, ILLEGAL_SIZE = 0x8002000B, ILLEGAL_COUNT = 0x8002000F, INVALID_UID = 0x80024501, ILLEGAL_BLOCK_ID = 0x80024701,
    ILLEGAL_MEMBLOCK_SIZE = 0x80024B05, NO_MEMORY = 0x8002710B, WAIT_TIMEOUT = 0x80028005, WAIT_DELETE = 0x80028006,
    UNKNOWN_THREAD_ID = 0x80028021, ILLEGAL_STACK_SIZE = 0x80028024, DORMANT = 0x80028027, NOT_DORMANT = 0x80028028,
    UNKNOWN_EVF_ID = 0x800280E1, EVF_COND = 0x800280E3, UNKNOWN_SEMA_ID = 0x80028101, SEMA_ZERO = 0x80028102, SEMA_OVF = 0x80028103,
    // (the "light" versions of these are 0x40 higher)
    UNKNOWN_MUTEX_ID = 0x80028141, MUTEX_RECURSIVE = 0x80028142, MUTEX_UNLOCK_UDF = 0x80028144,
    MUTEX_FAILED_TO_OWN = 0x80028145, MUTEX_NOT_OWNED = 0x80028146,
    UNKNOWN_COND_ID = 0x800281A1, // (and this one's is 0x20 higher)
};
}

enum class TState { Dormant, Ready, Waiting };

struct Thread {
    u32 uid; std::string name; u32 entry; int init_priority, priority;
    u32 stack, stack_size, tls_block, attr, affinity;
    TState state = TState::Dormant;
    CpuContext ctx;
    u32 exit_status = 0; bool delete_on_exit = false;
    u64 last_run = 0, clocks = 0;
    // While waiting: `poll` is asked each time the object changes; true wakes us with `result`.
    u32 wait_uid = 0; u64 wait_seq = 0, deadline = 0; u32 timeout_ptr = 0;
    std::function<bool(u32& result)> poll;
    std::function<void()> on_timeout;
    // Given a light lock, but not run since: until it does run, whoever asks for the lock first has it, and this goes back to how it was waiting.
    u64 offered = 0; // when it was first offered the lock it's waiting for
    u32 given = 0; struct Before { u32 uid, timeout_ptr; u64 seq, deadline; std::function<bool(u32&)> poll; std::function<void()> on_timeout; } before{};
    bool suspended = false;               // held still by another thread: whatever else, it isn't run
    bool signalled = false; int signals = 0; // (the second is for sceKernelSendSignal)
    u32 willing = 0, asked[4]{}, calling = 0; // in a call that its callbacks may interrupt: where that was made from, and with what. And the callback it's in
    bool overlays_off = false;            // see fios.cpp
    std::function<void()> then;           // when it ends
};
struct Mutex { std::string name; bool recursive, light; u32 owner = 0; int count = 0; };
struct Sema { std::string name; int count, max; int init = 0; };
struct MsgPipe { std::string name; u32 size, attr; std::vector<u8> data; };
struct EventFlag { std::string name; u32 bits; u64 user = 0; bool resets = false; }; // (the last two are for "simple events")
struct Cond { std::string name; u32 mutex; bool light; };
struct MemBlock { std::string name; u32 base, size, type; };

class Kernel {
public:
    static constexpr int CORES = 3;
    static constexpr u32 SVC_THREAD_RETURN = 0xFFFFFF;
    static constexpr u64 HZ_PER_US = 444, SLICE = 20000, FOREVER = ~0ull;

    Kernel(Memory& m, Cpu& c, Linker& l);

    // Threads
    Thread* create_thread(const std::string& name, u32 entry, int prio, u32 stack, u32 attr, u32 affinity, u32& error);
    void start_thread(Thread& t, u32 arg_size, u32 arg_ptr);
    void exit_current(u32 status, bool del);
    bool delete_thread(u32 uid);
    Thread* thread(u32 uid);            // 0 means the calling one
    Thread* current = nullptr;

    // Waiting. `timeout_ptr` is a guest pointer to microseconds, or 0 for ever.
    void wait(u32 uid, std::function<bool(u32&)> poll, u32 timeout_ptr = 0, std::function<void()> on_timeout = {});
    void sleep_until(u64 us, u32 result = 0);
    void poll_every(u64 us, std::function<bool(u32& result)> poll); // for things outside, which can't wake us
    void wake(u32 uid);                 // the object changed: let its waiters have another look
    void wake_deleted(u32 uid, u32 why = err::WAIT_DELETE);
    void offer(Thread& t, u32 uid, u32 result, Thread::Before&& before);
    void rewait(Thread& t, u32 uid, std::function<bool(u32&)> poll);

    // Mutexes, shared by the ordinary and light ones, and used by conditions
    u32 lock(u32 uid, int n, u32 timeout_ptr, bool try_only, bool light);
    u32 unlock(u32 uid, int n, bool light);
    u32 cond_wait(u32 uid, u32 timeout_ptr, bool light);
    u32 cond_signal(u32 uid, bool all, bool light);

    u64 now() const;                    // microseconds since start
    void skip(u64 us) { host_start_ += us; } // time that shouldn't count, such as while paused
    std::string trouble;                // why it stopped, if something went wrong
    // In real time: how long before each deadline to stay awake for it rather than sleep. Phones slow the
    // processor down until the work only just fits, which leaves nothing to spare; this keeps it up.
    u64 awake_us = 0;
    u64 idle_us = 0;                    // spent waiting so far, asleep or not
    bool real_time = false;             // otherwise time only passes as the guest runs or sleeps
    enum class Stop { None, Exit, Fault, Deadlock, Limit } stop = Stop::None;
    u32 exit_code = 0;
    std::function<bool()> each_round;   // return false to stop
    void run();
    void fault(const std::string& what, u32 pc);
    // Some programs have a thread that waits for the others' faults, and puts them right. (Mono does: that's how C# gets its NullReferenceException.)
    static constexpr u32 FAULTS = 1; struct Fault { u32 thread, pc, address; }; std::vector<Fault> faults; // waited for under this number
    bool hand_over(u32 pc, u32 address);  // true if somebody will
    struct Callback { u32 function, common, each = 0, thread = 0, times = 0, argument = 0; };
    bool due(const Thread& t) const { for (auto& [id, c] : callbacks) if (c.thread == t.uid && c.times) return true; return false; }
    void notify(Callback& c, u32 argument);
    std::string describe_threads() const;

    u32 new_uid() { return next_uid_ += 2; }
    std::map<u32, std::unique_ptr<Thread>> threads;
    std::map<u32, Mutex> mutexes; std::map<u32, Sema> semas; std::map<u32, EventFlag> flags;
    struct Timer { bool on = false; u64 so_far = 0, from = 0; }; std::map<u32, Timer> timers;
    std::map<u32, Callback> callbacks; // `each`: the thread that calls it at each refresh of the screen, if it's wanted then. Otherwise it's `thread` that calls it, when it's been notified
    std::map<u32, Cond> conds; std::map<u32, MsgPipe> pipes; std::map<u32, MemBlock> blocks;
    Memory& mem; Cpu& cpu; Linker& linker;
private:
    void ready(Thread& t, u32 result);
    void park(Thread& t);
    void look_again(Thread& t, u64 us, std::function<bool(u32&)> poll);
    void expire();
    Thread* pick(int core, const std::vector<Thread*>& taken);
    u32 next_uid_ = 0x40010001, trampoline_ = 0; u64 seq_ = 0, clock_ = 0; // clock_ in CPU cycles
    u64 host_start_;
};
