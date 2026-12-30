// SPDX-License-Identifier: GPL-3.0-or-later
#include "memory.h"
#include <algorithm>
#include <sys/mman.h>

#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
static constexpr size_t SPACE = (1ull << 32) + 0x10000; // (a little over, for reads that straddle the top)

Memory::Memory() {
    void* p = mmap(nullptr, SPACE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) throw Error("couldn't reserve 4 GB of address space");
    base_ = static_cast<u8*>(p);
}
Memory::~Memory() { munmap(base_, SPACE); }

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
    // Replacing the mapping both frees the pages and makes them fault again.
    mmap(base_ + base, host_round(it->second.size), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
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
    auto b = find(addr);
    if (!b) return false;
    u64 end = u64(addr) + len; // it can run on into the next block, if there's no gap
    while (end > u64(b->base) + b->size) { auto it = blocks_.find(b->base + b->size); if (it == blocks_.end()) return false; b = &it->second; }
    return true;
}
u8* Memory::host(u32 addr, u32 len) const {
    if (!valid(addr, len)) throw GuestFault(addr, fmt("bad guest pointer %08x (%u bytes)", addr, len));
    return base_ + addr;
}
std::string Memory::cstr(u32 addr, u32 max) const {
    std::string s;
    for (u32 i = 0; i < max; i++) { char c = char(*host(addr + i, 1)); if (!c) break; s += c; }
    return s;
}
