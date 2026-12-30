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
        if (m->meets_guard(a, 1)) { std::lock_guard g(m->guard_lock_); while (!m->guard_of_.empty()) m->take_off(m->guard_of_.begin()); } // (never go round for ever)
        return;
    }
    const struct sigaction& old = sig == SIGSEGV ? before_segv : before_bus;
    if (old.sa_flags & SA_SIGINFO) return old.sa_sigaction(sig, info, context);
    if (old.sa_handler != SIG_DFL && old.sa_handler != SIG_IGN) return old.sa_handler(sig);
    sigaction(sig, &old, nullptr); // it'll happen again, and be dealt with as usual
}
void Memory::watch() {
    static thread_local Bytes room; room.resize(2 << 20); stack_t s{}; s.ss_sp = room.data(); s.ss_size = room.size(); sigaltstack(&s, nullptr); // drivers want more room than a thread gets for this
    watched = this; static bool once = false; if (once) return; once = true;
    struct sigaction a{}; a.sa_sigaction = fault; a.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART; sigemptyset(&a.sa_mask); sigaction(SIGSEGV, &a, &before_segv); sigaction(SIGBUS, &a, &before_bus);
}
bool Memory::guard(u32 addr, u32 len) {
    static const u64 page = u64(sysconf(_SC_PAGESIZE)); u64 from = (addr + page - 1) & ~(page - 1), to = (u64(addr) + len) & ~(page - 1); if (from >= to) return false;
    std::lock_guard g(guard_lock_);
    if (auto it = guard_of_.find(addr); it != guard_of_.end()) { if (guards_[it->second] == to) return true; take_off(it); }
    auto it = guards_.lower_bound(u32(from) + 1); if ((it != guards_.end() && it->first < to) || (it != guards_.begin() && std::prev(it)->second > from)) return false;
    guards_[u32(from)] = to; guard_of_[addr] = u32(from); guarding_ = u32(guards_.size());
    if (mprotect(base_ + from, to - from, PROT_NONE)) { take_off(guard_of_.find(addr)); return false; }
    return true;
}
void Memory::take_off(std::map<u32, u32>::iterator it) { auto g = guards_.find(it->second); mprotect(base_ + g->first, g->second - g->first, PROT_READ | PROT_WRITE); guards_.erase(g); guard_of_.erase(it); guarding_ = u32(guards_.size()); }
void Memory::unguard(u32 addr) { std::lock_guard g(guard_lock_); if (auto it = guard_of_.find(addr); it != guard_of_.end()) take_off(it); }

// Blocks are placed on 64 KB boundaries, so this also works on hosts with 16 KB pages.
static u32 host_round(u32 size) { return (size + 0xFFFF) & ~0xFFFFu; }

void Memory::map(u32 base, u32 size, const char* name) {
    u64 end = u64(base) + host_round(size);
    if (!size || (base & 0xFFFF) || end > (1ull << 32)) throw Error(fmt("bad mapping %08x+%x", base, size));
    for (auto& [b, k] : blocks_)
        if (base < u64(b) + host_round(k.size) && b < end) throw Error(fmt("mapping %08x overlaps %s", base, k.name.c_str()));
    if (mprotect(base_ + base, host_round(size), PROT_READ | PROT_WRITE)) throw Error("out of host memory");
    blocks_[base] = {base, size, name};
    for (u32 i = 0; i < host_round(size) >> 16; i++) filled_[(base >> 16) + i].store(std::min(0x10000u, size - (i << 16)), std::memory_order_release);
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
    for (u32 i = 0; i < host_round(it->second.size) >> 16; i++) filled_[(base >> 16) + i].store(0, std::memory_order_release);
    blocks_.erase(it);
    return true;
}
const Memory::Block* Memory::find(u32 addr) const {
    auto it = blocks_.upper_bound(addr);
    if (it == blocks_.begin()) return nullptr;
    --it;
    return addr - it->first < it->second.size ? &it->second : nullptr;
}
bool Memory::valid(u32 addr, u32 len) const {
    u64 at = addr; const u64 end = at + std::max(len, 1u); if (end > 1ull << 32) return false;
    for (u64 page = at >> 16; page << 16 < end; page++) if (const u32 n = filled_[size_t(page)].load(std::memory_order_acquire); (page << 16) + n < std::min(end, (page + 1) << 16)) return false; // (from one block into the next is fine, if there's no gap)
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
