// SPDX-License-Identifier: GPL-3.0-or-later
#include "gxp.h"
#include <set>

namespace gxp {
// Some programs read what's in the picture only to blend with it, in their last instruction, in one of the ways that graphics processors
// do by themselves. They do it far faster, so it's left to them.
static void leave_blending(Program& p) {
    auto& c = p.primary; if (!p.reads_colour || p.result.type != 7 || p.result.reg || c.empty()) return;
    const u64 MOVE = 0x50A10009A0000000ull; size_t at = c.size() - 1; const bool moved = c[at] == MOVE; if (moved) { if (!at) return; at--; } // O0 = PA0
    const u32 hi = u32(c[at] >> 32), lo = u32(c[at]); if ((hi & 3) != (moved ? 2u : 1u)) return;
    struct Way { u32 hi, lo; Program::Blend b; }; static const Way ways[] = { // from O0, and PA0 or SA0
        {0x809080D8, 0x90000000, {true, 1, 4, 5}}, {0x809080C0, 0x90000000, {true, 1, 4, 1}}, {0x80908120, 0x90000000, {true, 1, 8, 9}}, {0x81900080, 0x90000000, {true, 1, 7, 0}}, {0x81900020, 0x60040000, {true, 3, 4, 1}}, {0x90800880, 0x90000000, {true, 1, 0, 1, 4}}}; // (the last leaves colours alone)
    for (auto& w : ways) for (u32 bank : {2u, 3u}) {
        const u32 want = w.lo >> 28 == 9 ? bank << 30 | 1u << 28 : 1u << 30 | bank << 28 | 0x40000; if ((hi & ~3u) != w.hi || (lo & ~(want & 0x40000 ? 0x10000u : 0u)) != want) continue;
        for (size_t i = 0; i < at; i++) { const u32 l = u32(c[i]), g = u32(c[i] >> 32); if (g >> 27 < 0x1E && ((l >> 30 == 1 && !(g >> 17 & 1)) || ((l >> 28 & 3) == 1 && !(g >> 16 & 1)))) return; } // it may use what it's read for more than that
        c[at] = (MOVE & ~0xC0000000ull) | u64(bank) << 30; if (moved) c[at] = (c[at] & ~(3ull << 32)) | 2ull << 32;
        p.blend = w.b; p.reads_colour = false; return;
    }
}
Program parse(const u8* d, size_t size) {
    auto w = [&](size_t o) { return rd<u32>(d, size, o); };
    auto ptr = [&](size_t o) { return o + w(o); };  // offsets are from the field that holds them
    if (w(0) != 0x00505847) throw Error("not a shader");
    Program p; p.size = w(8); p.flags = w(0x14); p.fragment = p.flags & 1; p.reads_colour = p.fragment && p.flags & 0x80;
    u32 n = w(0x24); size_t at = ptr(0x28);
    if (n > 1024) throw Error("shader is damaged");
    for (u32 i = 0; i < n; i++, at += 16) {
        Parameter q; u32 f = w(at + 4), s = w(at + 8);
        for (size_t c = ptr(at); char ch = char(rd<u8>(d, size, c)); c++) q.name += ch;
        q.category = f & 15; q.type = f >> 4 & 15; q.components = f >> 8 & 15; q.container = f >> 12 & 15;
        q.semantic = f >> 16 & 255; q.semantic_index = f >> 24; q.array = s; q.resource = w(at + 12);
        p.parameters.push_back(q);
    }
    p.pa_count = rd<u16>(d, size, 0x30); p.sa_count = rd<u16>(d, size, 0x32); p.default_uniforms = w(0x64);
    auto code = [&](size_t count, size_t from, std::vector<u64>& out) {
        u32 c = w(count); size_t a = ptr(from);
        if (c > 65536) throw Error("shader is damaged");
        for (u32 i = 0; i < c; i++) out.push_back(rd<u64>(d, size, a + size_t(i) * 8));
    };
    code(0x3C, 0x40, p.primary); code(0x44, 0x48, p.secondary);
    u32 lits = w(0x70); at = ptr(0x74);
    for (u32 i = 0; i < lits && i < 1024; i++) p.literals.push_back({w(at + i * 8), w(at + i * 8 + 4)});
    u32 cons = w(0x90); at = ptr(0x94);
    for (u32 i = 0; i < cons && i < 64; i++) p.containers.push_back({rd<u16>(d, size, at + i * 8), rd<u16>(d, size, at + i * 8 + 4), rd<u16>(d, size, at + i * 8 + 6)});
    // Textures' descriptions fill gaps among the literals, a register at a time.
    u32 base = 0; for (auto& c : p.containers) if (c.index == Program::LITERALS) base = c.base;
    u32 descs = w(0x80); if (descs) at = ptr(0x84);
    for (u32 i = 0; i < descs && i < 256; i++) { u32 x = w(at + i * 4); if ((x & 3) == 0) p.samplers[base + (x >> 16)] = (x & 0xFFFF) / 4; }
    u32 blocks = w(0x78); if (blocks) at = ptr(0x7C);
    for (u32 i = 0; i < blocks && i < 32; i++) {
        gxp::Program::Block k{rd<u16>(d, size, at + i * 8), base + rd<u16>(d, size, at + i * 8 + 2), i32(w(at + i * 8 + 4)), p.blocks_size, 0};
        if (k.index == Program::OWN_MEMORY) continue; // where its lists are kept while it runs: ours are kept elsewhere
        if (k.index == Program::DEFAULT_UNIFORMS) k.size = p.default_uniforms * 4;
        else for (auto& q : p.parameters) if (q.category == Parameter::UniformBuffer && q.resource == k.index) k.size = q.array;
        if (!k.size && k.index < Program::DEFAULT_UNIFORMS) continue; // the first kits' compiler always lists 2 and 3, though there may be no such thing
        if (!k.size || k.size > 1 << 20) throw Error("a shader's uniform buffer isn't described");
        // Nothing stops a program reading past the end of a list, and there are games whose lists of bones are longer than they say.
        if (!p.fragment && k.index < Program::DEFAULT_UNIFORMS && k.size <= 4096) for (auto& q : p.parameters) if (q.category == Parameter::Uniform && q.container == 3 && q.array > 16 && q.array * 16 == k.size) { k.sure = k.size; k.size *= 4; break; }
        p.blocks_size += (k.size + 15) & ~15u; p.blocks.push_back(k);
    }
    // The first kits' compiler has small buffers put in registers before the program starts, as the default uniforms are.
    for (auto& c : p.containers) if (c.index < Program::DEFAULT_UNIFORMS && c.size) { p.blocks.push_back({c.index, Program::NOWHERE, 0, p.blocks_size, c.size * 4}); p.blocks_size += (c.size * 4 + 15) & ~15u; }
    for (auto* part : {&p.secondary, &p.primary}) for (u64 x : *part) if (x >> 59 == 0x1C)
        if (auto it = p.samplers.find(u32(x >> 7 & 127) * 2); it != p.samplers.end()) p.reads.push_back({it->second, (x >> 42 & 3) == 2});
    size_t v = ptr(0x2C);
    if (p.fragment) {
        u32 res = w(v + 8); p.result = {res & 0xFFFF, res >> 16 & 255, res >> 24};
        u32 c = rd<u16>(d, size, v + 12); at = ptr(v + 16);
        for (u32 i = 0; i < c && i < 32; i++, at += 16) {
            u32 a = w(at), s = w(at + 8); Input in;
            u32 tc = a & 15, var = a >> 12 & 15;
            if (var != 15) { in.varying = int(var); in.varying_half = (a >> 28 & 3) == 2; in.varying_regs = (s >> 4 & 3) + 1; }
            if (tc != 15) {
                in.coord = int(tc); in.unit = w(at + 4); in.cube = (a >> 8 & 3) == 3; in.divided = (a >> 8 & 3) == 2;
                switch (s >> 6 & 3) { case 0: in.texture_regs = 1; break; case 1: in.texture_regs = 2; break; default: in.texture_regs = 4; }
            }
            p.inputs.push_back(in);
        }
    } else {
        p.varyings_out = w(v + 16); p.coords_out = w(v + 20);
        auto& o = p.out; int next = 4; o.position = 0;
        auto take = [&](bool there, int count) { int r = there ? next : -1; if (there) next += count; return r; };
        o.color[0] = take(p.varyings_out & 0x800, 4); o.color[1] = take(p.varyings_out & 0x400, 4); o.fog = take(p.varyings_out & 0x200, 2);
        for (int i = 0; i < 10; i++) {
            u32 k = p.coords_out >> (i * 3) & 7; // 1: two components, 3: three, 7: four
            o.coord_n[i] = k == 7 ? 4 : k == 3 ? 3 : k ? 2 : 0; o.coord[i] = take(k, o.coord_n[i]);
        }
        o.psize = take(p.varyings_out & 0x100, 1);
        o.total = p.varyings_out >> 24;
    }
    std::set<u8> textures, buffers; // (`inputs` and `reads` are there in case one has no name)
    for (auto& q : p.parameters) { if (q.category == Parameter::Sampler && q.resource < 16) textures.insert(u8(q.resource)); if (q.category == Parameter::UniformBuffer && q.resource < Program::DEFAULT_UNIFORMS) buffers.insert(u8(q.resource)); }
    for (auto& i : p.inputs) if (i.coord >= 0 && i.unit < 16) textures.insert(u8(i.unit));
    for (auto& r : p.reads) if (r.unit < 16) textures.insert(u8(r.unit));
    p.textures_used.assign(textures.begin(), textures.end()); p.buffers_used.assign(buffers.begin(), buffers.end());
    leave_blending(p); p.raw.assign(d, d + size); return p;
}
}
