// SPDX-License-Identifier: GPL-3.0-or-later
#include "module.h"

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

void Linker::relocate(Module& m, const Bytes& r) {
    auto base = [&](u32 seg) -> u32 {
        if (seg == 15) return 0;
        if (seg >= m.segs.size()) throw Error("relocation names a missing segment");
        return m.segs[seg].base;
    };
    for (size_t p = 0; p + 4 <= r.size();) {
        u32 a = rd<u32>(r, p), form = a & 15, sym = (a >> 4) & 15, code = (a >> 8) & 255, seg = (a >> 16) & 15;
        if (form == 0) {
            u32 add = rd<u32>(r, p + 4), off = rd<u32>(r, p + 8), code2 = (a >> 20) & 255, dist2 = a >> 28;
            apply(m, code, seg, off, base(sym) + add);
            if (code2) apply(m, code2, seg, off + dist2 * 2, base(sym) + add);
            p += 12;
        } else if (form == 1) {
            u32 b = rd<u32>(r, p + 4);
            apply(m, code, seg, (a >> 20) | (b & 0xFFFFF) << 12, base(sym) + (b >> 20));
            p += 8;
        } else {
            // Forms 2-9 are the compact ones Sony's own modules use (stage 4).
            throw Error(fmt("compact relocation form %u isn't handled yet", form));
        }
    }
}

Module& Linker::load(const Elf& elf) {
    if (elf.type != Elf::EXEC && elf.type != Elf::RELEXEC) throw Error(fmt("executable type %04x isn't supported", elf.type));
    auto owned = std::make_unique<Module>(); Module& m = *owned;
    for (auto& s : elf.segments) {
        if (s.type != Elf::LOAD) continue;
        Module::Seg g{s.vaddr, 0, s.memsz};
        if (s.memsz) {
            if (elf.type == Elf::EXEC) { mem.map(s.vaddr, s.memsz, "module"); g.base = s.vaddr; }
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
        if (nv) logf(Log::Warn, "%s imports %u variables from %s, which isn't handled yet", m.name.c_str(), nv, imp.library_name.c_str());
        a += size;
    }
    modules.push_back(std::move(owned));
    return m;
}

void Linker::link(Module& m) {
    for (auto& [stub, imp] : pending_[&m]) {
        u64 k = key(imp.library, imp.nid);
        auto e = exports_.find(k);
        if (e != exports_.end() && !prefer_hle(imp.library, imp.nid)) {
            mem.write<u32>(stub, 0xE51FF004);        // ldr pc, [pc, #-4]
            mem.write<u32>(stub + 4, e->second);
            continue;
        }
        auto [it, fresh] = index_.try_emplace(k, u32(imports.size()));
        if (fresh) imports.push_back(imp);
        mem.write<u32>(stub, 0xEF000000 | it->second); // svc #index
        mem.write<u32>(stub + 4, 0xE12FFF1E);          // bx lr
    }
    pending_.erase(&m);
}

std::string Linker::where(u32 addr) const {
    for (auto& m : modules)
        for (size_t i = 0; i < m->segs.size(); i++)
            if (addr - m->segs[i].base < m->segs[i].size)
                // The address in the module's own ELF, as addr2line wants it.
                return fmt("%s:%zu+%x (elf %08x)", m->name.c_str(), i, addr - m->segs[i].base, addr - m->segs[i].base + m->segs[i].vaddr);
    return "?";
}
