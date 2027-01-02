// SPDX-License-Identifier: GPL-3.0-or-later
#include "module.h"
#include <algorithm>

// One relocation: put `s` (symbol + addend) at segment `seg`, offset `off`.
void Linker::apply(Module& m, u32 code, u32 seg, u32 off, u32 s) {
    if (code == 0 || code == 40) return; // NONE, V4BX
    if (seg >= m.segs.size() || off > m.segs[seg].size || m.segs[seg].size - off < 4) throw Error("relocation is outside its segment");
    u32 p = m.segs[seg].base + off, w = mem.read<u32>(p);
    auto thumb_pair = [&](u32 hi, u32 lo) { mem.write<u16>(p, u16(hi)); mem.write<u16>(p + 2, u16(lo)); };
    u32 hi = w & 0xFFFF, lo = w >> 16;
    switch (code) {
    case 2: case 38: w = s; break;                                               // ABS32, TARGET1
    case 3: case 41: w = s - p; break;                                           // REL32, TARGET2
    case 42: w = (w & 0x80000000) | ((s - p) & 0x7FFFFFFF); break;               // PREL31
    case 28: case 29: w = (w & 0xFF000000) | (((s - p) >> 2) & 0xFFFFFF); break; // CALL, JUMP24
    case 43: w = (w & 0xFFF0F000) | (s & 0xFFF) | ((s & 0xF000) << 4); break;    // MOVW
    case 44: s >>= 16; w = (w & 0xFFF0F000) | (s & 0xFFF) | ((s & 0xF000) << 4); break; // MOVT
    case 47: case 48:                                                          // Thumb MOVW, MOVT
        if (code == 48) s >>= 16;
        thumb_pair((hi & 0xFBF0) | ((s >> 1) & 0x400) | ((s >> 12) & 0xF), (lo & 0x8F00) | ((s << 4) & 0x7000) | (s & 0xFF));
        return;
    case 10: {                                                                 // Thumb BL
        u32 v = s - p, sign = (v >> 24) & 1, j1 = !(((v >> 23) & 1) ^ sign), j2 = !(((v >> 22) & 1) ^ sign);
        thumb_pair((hi & 0xF800) | (sign << 10) | ((v >> 12) & 0x3FF), (lo & 0xD000) | (j1 << 13) | (j2 << 11) | ((v >> 1) & 0x7FF));
        return; }
    default: throw Error(fmt("relocation type %u isn't handled yet", code));
    }
    mem.write<u32>(p, w);
}

// Ten forms: 0 and 1 stand alone; the rest, in Sony's own modules, follow on from the one before.
void Linker::relocate(Module& m, const Bytes& r) {
    auto base = [&](u32 seg) -> u32 {
        if (seg == 15) return 0;
        if (seg >= m.segs.size()) throw Error("relocation names a missing segment");
        return m.segs[seg].base;
    };
    u32 seg = 0, off = 0, s = 0, code = 0, code2 = 0;
    auto pair = [&](u32 step, u32 dist) { off += step; apply(m, code, seg, off, s); if (code2) apply(m, code2, seg, off + dist, s); };
    auto pointer = [&](u32 step) { // a whole address, which is already there but for where we've put things
        off += step; if (seg >= m.segs.size() || m.segs[seg].size < 4 || off > m.segs[seg].size - 4) throw Error("relocation is outside its segment");
        u32 v = mem.read<u32>(m.segs[seg].base + off);
        for (auto& g : m.segs) if (v - g.vaddr < g.size) { mem.write<u32>(m.segs[seg].base + off, v - g.vaddr + g.base); return; }
        throw Error(fmt("relocation of %08x, which is nowhere", v)); };
    for (size_t p = 0; p + 4 <= r.size();) {
        u32 a = rd<u32>(r, p), form = a & 15, sym = a >> 4 & 15;
        switch (form) {
        case 0: code = a >> 8 & 255; code2 = a >> 20 & 127; seg = a >> 16 & 15; s = base(sym) + rd<u32>(r, p + 4); off = rd<u32>(r, p + 8); pair(0, a >> 27); p += 12; break;
        case 1: { u32 b = rd<u32>(r, p + 4); code = a >> 8 & 255; code2 = 0; seg = a >> 16 & 15; off = a >> 20 | (b & 0x3FF) << 12; s = base(sym) + (b >> 10); pair(0, 0); p += 8; break; }
        case 2: code = a >> 8 & 255; code2 = 0; s = base(sym) + rd<u32>(r, p + 4); pair(a >> 16, 0); p += 8; break;
        case 3: code = a >> 8 & 1 ? 47 : 43; code2 = code + 1; s = base(sym) + rd<u32>(r, p + 4); pair(a >> 9 & 0x3FFFF, a >> 27); p += 8; break;
        case 4: pair(a >> 4 & 0x7FFFFF, a >> 27); p += 4; break;
        case 5: pair(a >> 4 & 0x1FF, a >> 13 & 31); pair(a >> 18 & 0x1FF, a >> 27); p += 4; break;
        case 6: pointer(a >> 4); code = 2; code2 = 0; p += 4; break;
        case 7: case 8: case 9: { // several, so many words apart
            u32 each = form == 7 ? 7 : form == 8 ? 4 : 2, v = a >> 4; do pointer((v & ((1u << each) - 1)) * 4); while (v >>= each);
            code = 2; code2 = 0; p += 4; break; }
        default: throw Error(fmt("relocation form %u isn't known", form));
        }
    }
}

Module& Linker::load(const Elf& elf) {
    if (elf.type != Elf::EXEC && elf.type != Elf::RELEXEC) throw Error(fmt("executable type %04x isn't supported", elf.type));
    auto owned = std::make_unique<Module>(); Module& m = *owned;
    // A fixed program's parts can follow each other more closely than our blocks can, so they share one.
    if (elf.type == Elf::EXEC) {
        u32 lo = ~0u, hi = 0; for (auto& s : elf.segments) if (s.type == Elf::LOAD && s.memsz) { if (s.vaddr + s.memsz < s.vaddr) throw Error("a part of the program is out of bounds"); lo = std::min(lo, s.vaddr); hi = std::max(hi, s.vaddr + s.memsz); }
        if (lo < hi) { if (hi - lo > 256 << 20) throw Error("the program's parts are too far apart"); lo &= ~0xFFFFu; mem.map(lo, hi - lo, "module"); }
    }
    for (auto& s : elf.segments) {
        if (s.type != Elf::LOAD) continue;
        Module::Seg g{s.vaddr, 0, s.memsz};
        if (s.memsz) {
            if (elf.type == Elf::EXEC) g.base = s.vaddr;
            else g.base = mem.allocate(s.memsz, "module");
            if (!g.base) throw Error("no room for the module");
            if (!s.data.empty()) std::memcpy(mem.host(g.base, u32(s.data.size())), s.data.data(), s.data.size());
        }
        m.segs.push_back(g);
    }
    if (m.segs.empty()) throw Error("nothing to load");
    for (auto& s : elf.segments)
        if (s.type == Elf::SCE_RELA) relocate(m, s.data);

    u32 seg = elf.entry >> 30;
    if (seg >= m.segs.size()) throw Error("module info is missing");
    u32 b = m.segs[seg].base, info = b + (elf.entry & 0x3FFFFFFF);
    auto word = [&](u32 off) { return mem.read<u32>(info + off); };
    m.name = mem.cstr(info + 4, 27);
    if (u32 v = word(0x44); v && v != ~0u) m.start = b + v;
    if (u32 v = word(0x48); v && v != ~0u) m.stop = b + v;
    for (u32 i = 0; i < 4; i++) m.unwind[i] = b + word(0x4C + i * 4);
    if (u32 v = word(0x38)) { m.tls_start = b + v; m.tls_filesz = word(0x3C); m.tls_memsz = word(0x40); }

    for (u32 a = b + word(0x24), end = b + word(0x28); a < end;) {
        u32 size = mem.read<u8>(a);
        if (size < 0x20) throw Error("export table is damaged");
        u32 nf = mem.read<u16>(a + 6), nv = mem.read<u32>(a + 8), lib = mem.read<u32>(a + 0x10);
        u32 nids = mem.read<u32>(a + 0x18), ents = mem.read<u32>(a + 0x1C);
        bool main = mem.read<u16>(a + 4) & 0x8000;
        for (u32 i = 0; i < nf + nv; i++) {
            u32 nid = mem.read<u32>(nids + i * 4), at = mem.read<u32>(ents + i * 4);
            if (!main) exports_[key(lib, nid)] = at;
            else if (i < nf && nid == 0x935CD196) m.start = at;
            else if (i < nf && nid == 0x79F8E492) m.stop = at;
            else if (i >= nf && nid == 0x70FBA1E7) m.process_param = at;
        }
        a += size;
    }
    auto& pend = pending_[&m];
    for (u32 a = b + word(0x2C), end = b + word(0x30); a < end;) {
        u32 size = mem.read<u8>(a), nf = mem.read<u16>(a + 6), nv = mem.read<u16>(a + 8);
        if (size != 0x34 && size != 0x24) throw Error(fmt("import table entry of %u bytes isn't handled", size));
        u32 q = size == 0x34 ? a + 0x10 : a + 0x0C, name = mem.read<u32>(q + 4), fq = size == 0x34 ? q + 12 : q + 8;
        Import imp{mem.read<u32>(q), 0, name ? mem.cstr(name, 64) : "?"};
        u32 nids = mem.read<u32>(fq), ents = mem.read<u32>(fq + 4);
        for (u32 i = 0; i < nf; i++) {
            imp.nid = mem.read<u32>(nids + i * 4);
            pend.push_back({mem.read<u32>(ents + i * 4), imp});
        }
        // Variables: each has a list of the places in the module that want its address. The first word is 16 times the list's size.
        u32 vnids = nv ? mem.read<u32>(fq + 8) : 0, vents = nv ? mem.read<u32>(fq + 12) : 0;
        for (u32 i = 0; i < nv; i++) {
            imp.nid = mem.read<u32>(vnids + i * 4); variables_wanted_[&m].push_back({mem.read<u32>(vents + i * 4), imp});
        }
        a += size;
    }
    modules.push_back(std::move(owned));
    return m;
}

u32 Linker::variable(const Import& i) {
    auto e = exports_.find(key(i.library, i.nid)); if (e != exports_.end()) return e->second;
    u32& at = variables_[key(i.library, i.nid)]; if (at) return at;
    at = mem.allocate(0x1000, "system variable"); if (!at) throw Error("no room for the system's variables");
    if (i.nid == 0x93B8AA67) mem.write<u32>(at, 0x5AFE57AC); // __stack_chk_guard: any number will do
    else if (i.nid == 0x936A5F31) mem.write<u32>(at, at + 0x100); // ScePerf: points to whether the developers' profiler is listening. It isn't
    else logf(i.library_name.compare(0, 3, "Sce") ? Log::Info : Log::Warn, "%s: variable %08x isn't known, so it's 0 for now", i.library_name.c_str(), i.nid);
    return at;
}
std::vector<std::string> Linker::wants(const Module& m) const {
    std::vector<std::string> r; auto it = pending_.find(&m); if (it == pending_.end()) return r;
    for (auto& p : it->second) if (!exports_.count(key(p.imp.library, p.imp.nid)) && std::find(r.begin(), r.end(), p.imp.library_name) == r.end()) r.push_back(p.imp.library_name);
    return r;
}

void Linker::place(Module& m, const Pending& p) {
    u32 t = p.stub, end = t + (mem.read<u32>(t) >> 4), at = variable(p.imp);
    for (t += 4; t + 8 <= end; t += 8) {
        u32 a2 = mem.read<u32>(t), seg = a2 >> 4 & 15, off = mem.read<u32>(t + 4); if ((a2 & 15) != 1) throw Error("a variable wanted in a way that isn't known");
        apply(m, a2 >> 8 & 255, seg, off, at + (a2 >> 16)); // the high half is how far into the variable
        if (changed && seg < m.segs.size()) changed((m.segs[seg].base + off) & ~3u, 8);
    }
}
void Linker::link(Module& m) {
    for (auto& p : variables_wanted_[&m]) { if (!exports_.count(key(p.imp.library, p.imp.nid))) late_.push_back({&m, p}); place(m, p); }
    variables_wanted_.erase(&m);
    for (const Pending& p : pending_[&m]) { join(p); stubs_.push_back(p); }
    pending_.erase(&m);
    // What was loaded before it may have been waiting for what it has: Final Fantasy X-2 has a library for each spell, all with the same two functions.
    auto its = [&](u32 at) { for (auto& s : m.segs) if (at - s.base < s.size) return true; return false; };
    for (const Pending& p : stubs_) if (!its(p.stub)) if (auto e = exports_.find(key(p.imp.library, p.imp.nid)); e != exports_.end() && its(e->second)) { join(p); if (changed) changed(p.stub, 8); }
    // Variables too: Unity loads the tables of a game's own C# only after it's been told where they'll be.
    late_.erase(std::remove_if(late_.begin(), late_.end(), [&](auto& x) { auto e = exports_.find(key(x.second.imp.library, x.second.imp.nid)); if (e == exports_.end() || !its(e->second)) return false; place(*x.first, x.second); return true; }), late_.end());
}
void Linker::join(const Pending& p) {
    const auto& [stub, imp] = p; u64 k = key(imp.library, imp.nid);
    if (auto e = exports_.find(k); e != exports_.end() && !prefer_hle(imp.library, imp.nid)) {
        mem.write<u32>(stub, 0xE51FF004);        // ldr pc, [pc, #-4]
        mem.write<u32>(stub + 4, e->second); return;
    }
    auto [it, fresh] = index_.try_emplace(k, u32(imports.size()));
    logf(Log::Trace, "stub %08x %08x %08x", stub, imp.library, imp.nid);
    if (fresh) imports.push_back(imp);
    mem.write<u32>(stub, 0xEF000000 | it->second); // svc #index
    mem.write<u32>(stub + 4, 0xE12FFF1E);          // bx lr
}
void Linker::unload(Module& m) {
    late_.erase(std::remove_if(late_.begin(), late_.end(), [&](auto& x) { return x.first == &m; }), late_.end());
    auto its = [&](u32 at) { for (auto& s : m.segs) if (at - s.base < s.size) return true; return false; };
    stubs_.erase(std::remove_if(stubs_.begin(), stubs_.end(), [&](const Pending& p) { return its(p.stub); }), stubs_.end());
    std::vector<u64> gone; for (auto& [k, at] : exports_) if (its(at)) gone.push_back(k);
    for (u64 k : gone) { exports_.erase(k); for (const Pending& p : stubs_) if (key(p.imp.library, p.imp.nid) == k) { join(p); if (changed) changed(p.stub, 8); } }
    for (auto& s : m.segs) if (s.base && s.size) { if (changed) changed(s.base, s.size); mem.release(s.base); }
    modules.erase(std::remove_if(modules.begin(), modules.end(), [&](auto& x) { return x.get() == &m; }), modules.end());
}

std::string Linker::where(u32 addr) const {
    for (auto& m : modules)
        for (size_t i = 0; i < m->segs.size(); i++)
            if (addr - m->segs[i].base < m->segs[i].size)
                // The address in the module's own ELF, as addr2line wants it.
                return fmt("%s:%zu+%x (elf %08x)", m->name.c_str(), i, addr - m->segs[i].base, addr - m->segs[i].base + m->segs[i].vaddr);
    return "?";
}
