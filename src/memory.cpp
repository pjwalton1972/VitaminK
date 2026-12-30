// SPDX-License-Identifier: GPL-3.0-or-later
#include "memory.h"
#include <algorithm>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
static constexpr size_t SPACE = (1ull << 32) + 0x10000; // (a little over, for reads that straddle the top)

Memory::Memory() {
    void* p = mmap(nullptr, SPACE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) throw Error("couldn't reserve 4 GB of address space");
    base_ = static_cast<u8*>(p);
}
static Memory* watched = nullptr; static struct sigaction before_segv, before_bus;
Memory::~Memory() { if (watched == this) watched = nullptr; munmap(base_, SPACE); }

// The recompiler has a handler of its own for faults. Ours goes in front of it, and passes on what isn't ours.
void Memory::fault(int sig, siginfo_t* info, void* context) {
    const u8* p = static_cast<const u8*>(info->si_addr);
    if (Memory* m = watched; m && p >= m->base_ && p < m->base_ + (1ull << 32)) if (const u32 a = u32(p - m->base_); m->meets_guard(a, 1)) {
        m->on_guarded(a, 1);
        if (m->meets_guard(a, 1)) { std::vector<u32> all; for (auto& [who, at] : m->guard_of_) all.push_back(who); for (u32 who : all) m->unguard(who); } // (never go round for ever)
        return;
    }
    const struct sigaction& old = sig == SIGSEGV ? before_segv : before_bus;
    if (old.sa_flags & SA_SIGINFO) return old.sa_sigaction(sig, info, context);
    if (old.sa_handler != SIG_DFL && old.sa_handler != SIG_IGN) return old.sa_handler(sig);
    sigaction(sig, &old, nullptr); // it'll happen again, and be dealt with as usual
}
void Memory::watch() {
    signal_stack_.resize(2 << 20); stack_t s{}; s.ss_sp = signal_stack_.data(); s.ss_size = signal_stack_.size(); sigaltstack(&s, nullptr); // drivers want more room than a thread gets for this
    watched = this; static bool once = false; if (once) return; once = true;
    struct sigaction a{}; a.sa_sigaction = fault; a.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART; sigemptyset(&a.sa_mask); sigaction(SIGSEGV, &a, &before_segv); sigaction(SIGBUS, &a, &before_bus);
}
bool Memory::guard(u32 addr, u32 len) {
    static const u64 page = u64(sysconf(_SC_PAGESIZE)); u64 from = (addr + page - 1) & ~(page - 1), to = (u64(addr) + len) & ~(page - 1); if (from >= to) return false;
    if (auto it = guard_of_.find(addr); it != guard_of_.end()) { if (guards_[it->second] == to) return true; unguard(addr); }
    if (meets_guard(u32(from), u32(to - from)) || mprotect(base_ + from, to - from, PROT_NONE)) return false;
    guards_[u32(from)] = to; guard_of_[addr] = u32(from); return true;
}
void Memory::unguard(u32 addr) {
    auto it = guard_of_.find(addr); if (it == guard_of_.end()) return;
    auto g = guards_.find(it->second); mprotect(base_ + g->first, g->second - g->first, PROT_READ | PROT_WRITE); guards_.erase(g); guard_of_.erase(it);
}

// Blocks are placed on 64 KB boundaries, so this also works on hosts with 16 KB pages.
static u32 host_round(u32 size) { return (size + 0xFFFF) & ~0xFFFFu; }

void Memory::map(u32 base, u32 size, const char* name) {
    u64 end = u64(base) + host_round(size);
    if (!size || (base & 0xFFFF) || end > (1ull << 32)) throw Error(fmt("bad mapping %08x+%x", base, size));
    for (auto& [b, k] : blocks_)
        if (base < u64(b) + host_round(k.size) && b < end) throw Error(fmt("mapping %08x overlaps %s", base, k.name.c_str()));
    if (mprotect(base_ + base, host_round(size), PROT_READ | PROT_WRITE)) throw Error("out of host memory");
    blocks_[base] = {base, size, name};
}
u32 Memory::allocate(u32 size, const char* name, Region r, u32 align) {
    if (!size || size > r.end - r.begin) return 0;
    align = std::max(align, 0x10000u);
    u64 at = (u64(r.begin) + align - 1) & ~u64(align - 1);
    for (auto& [b, k] : blocks_) {
        u64 end = u64(b) + host_round(k.size);
        if (end <= at) continue;
        if (b >= at + host_round(size)) break;
        at = (end + align - 1) & ~u64(align - 1);
    }
    if (at + host_round(size) > r.end) return 0;
    map(u32(at), size, name);
    return u32(at);
}
bool Memory::release(u32 base) {
    auto it = blocks_.find(base);
    if (it == blocks_.end()) return false;
    if (on_release) on_release(base, it->second.size);
    // Replacing the mapping both frees the pages and makes them fault again.
    mmap(base_ + base, host_round(it->second.size), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
    last_ = nullptr; blocks_.erase(it);
    return true;
}
const Memory::Block* Memory::find(u32 addr) const {
    if (last_ && addr - last_->base < last_->size) return last_;
    auto it = blocks_.upper_bound(addr);
    if (it == blocks_.begin()) return nullptr;
    --it;
    return addr - it->first < it->second.size ? last_ = &it->second : nullptr;
}
bool Memory::valid(u32 addr, u32 len) const {
    auto b = find(addr);
    if (!b) return false;
    u64 end = u64(addr) + len; // it can run on into the next block, if there's no gap
    while (end > u64(b->base) + b->size) { auto it = blocks_.find(b->base + b->size); if (it == blocks_.end()) return false; b = &it->second; }
    return true;
}
u8* Memory::host(u32 addr, u32 len) const {
    if (!valid(addr, len)) throw GuestFault(addr, fmt("bad guest pointer %08x (%u bytes)", addr, len));
    if (len > 8 && on_guarded && meets_guard(addr, len)) on_guarded(addr, len); // (the kernel, reading a file into it, wouldn't set off a guard)
    return base_ + addr;
}
std::string Memory::cstr(u32 addr, u32 max) const {
    std::string s;
    for (u32 i = 0; i < max; i++) { char c = char(*host(addr + i, 1)); if (!c) break; s += c; }
    return s;
}
