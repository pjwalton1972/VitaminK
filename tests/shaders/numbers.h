// SPDX-License-Identifier: GPL-3.0-or-later
// Carries out shader instructions on plain numbers, to test the translator without a graphics chip.
#pragma once
#include "gxm/usse.h"
#include <cmath>
#include <map>

struct Numbers final : usse::Builder {
    std::vector<u32> v{0}; std::map<u64, u32> regs; std::map<u32, bool> preds; Bytes blocks; int rounds = 0; bool killed = false;
    std::function<void(u32 unit, const float* xyz, float* rgba)> texture;
    static float fl(u32 b) { float x; std::memcpy(&x, &b, 4); return x; }
    static u32 bi(float x) { u32 b; std::memcpy(&b, &x, 4); return b; }
    static float from_half(u32 h) {
        u32 s = h >> 15 & 1, e = h >> 10 & 31, m = h & 1023; float x = e == 0 ? std::ldexp(float(m), -24) : e == 31 ? (m ? NAN : INFINITY) : std::ldexp(float(m + 1024), int(e) - 25);
        return s ? -x : x;
    }
    static u32 to_half(float x) {
        if (std::isnan(x)) return 0x7E00;
        u32 s = std::signbit(x) ? 0x8000 : 0; x = std::fabs(x); if (x >= 65520) return s | 0x7C00;
        int e; std::frexp(x, &e); if (x == 0) return s; e = std::max(e - 1, -14);
        u32 m = u32(std::nearbyint(std::ldexp(x, 10 - e))); return s | (m < 1024 ? m : u32((e + 15) << 10) + m - 1024);
    }
    u32 put(u32 b) { v.push_back(b); return u32(v.size() - 1); }
    u32 put(float x) { return put(bi(x)); }
    float F(u32 i) const { return fl(v[i]); }
    static u64 key(usse::Bank b, u32 n) { return u64(b) << 32 | n; }
    float reg(usse::Bank b, u32 n) { return fl(regs[key(b, n)]); }
    void reg(usse::Bank b, u32 n, float x) { regs[key(b, n)] = bi(x); }

    u32 load(usse::Bank b, u32 n) override { return put(regs[key(b, n)]); }
    void store(usse::Bank b, u32 n, u32 x) override { regs[key(b, n)] = v[x]; }
    u32 load_from(usse::Bank b, u32 n, u32 more) override { return put(regs[key(b, n + v[more])]); }
    u32 front_facing() override { return put(1u); }
    u32 load_pred(u32 n) override { return put(u32(preds[n])); }
    void store_pred(u32 n, u32 x) override { preds[n] = v[x]; }
    u32 constant(u32 b) override { return put(b); }
    u32 as_float(u32 x) override { return x; }
    u32 as_bits(u32 x) override { return x; }
    u32 half(u32 x, u32 w) override { return put(from_half(v[x] >> (w * 16) & 0xFFFF)); }
    u32 halves(u32 l, u32 h) override { return put(to_half(F(l)) | to_half(F(h)) << 16); }
    u32 f1(F1 op, u32 a) override {
        float x = F(a);
        switch (op) { case F1::Neg: return put(-x); case F1::Abs: return put(std::fabs(x)); case F1::Fract: return put(x - std::floor(x)); case F1::Rcp: return put(1 / x); case F1::Rsq: return put(1 / std::sqrt(x));
        case F1::Log2: return put(std::log2(x)); case F1::Exp2: return put(std::exp2(x)); case F1::Floor: return put(std::floor(x)); case F1::Round: return put(std::nearbyint(x)); default: return put(0.f); }
    }
    u32 f2(F2 op, u32 a, u32 c) override { float x = F(a), y = F(c); return put(op == F2::Add ? x + y : op == F2::Mul ? x * y : op == F2::Min ? std::fmin(x, y) : std::fmax(x, y)); }
    u32 mad(u32 a, u32 b, u32 c) override { return put(F(a) * F(b) + F(c)); }
    template <class T> static bool cmp(Cmp op, T x, T y) { switch (op) { case Cmp::Lt: return x < y; case Cmp::Le: return x <= y; case Cmp::Eq: return x == y; case Cmp::Ne: return x != y; case Cmp::Gt: return x > y; default: return x >= y; } }
    u32 compare(Cmp op, u32 a, u32 b) override { return put(u32(cmp(op, F(a), F(b)))); }
    u32 compare_int(Cmp op, u32 a, u32 b) override { return put(u32(cmp(op, i32(v[a]), i32(v[b])))); }
    u32 u2(U2 op, u32 a, u32 c) override {
        u32 x = v[a], y = v[c];
        switch (op) { case U2::Mul: return put(x * y); case U2::Add: return put(x + y); case U2::And: return put(x & y); case U2::Or: return put(x | y); case U2::Xor: return put(x ^ y); case U2::Shl: return put(y > 31 ? 0u : x << y); case U2::Shr: return put(y > 31 ? 0u : x >> y); default: return put(u32(i32(x) >> std::min(y, 31u))); }
    }
    u32 to_int(u32 a, bool s) override { return put(s ? u32(i32(F(a))) : u32(F(a))); }
    u32 from_int(u32 a, bool s) override { return put(s ? float(i32(v[a])) : float(v[a])); }
    u32 logic_not(u32 a) override { return put(u32(!v[a])); }
    u32 logic_and(u32 a, u32 b) override { return put(u32(v[a] && v[b])); }
    u32 select(u32 c, u32 a, u32 b) override { return v[c] ? a : b; }
    Look last{}; float extra[6]{};
    void sample(const Look& l, u32* out) override { float xyz[3] = {F(l.at[0]), F(l.at[1]), F(l.at[2])}, r[4]; last = l; for (int i = 0; i < 6; i++) extra[i] = l.extra[i] ? F(l.extra[i]) : 0; texture(l.unit, xyz, r); for (int i = 0; i < 4; i++) out[i] = put(r[i]); }
    void corners(const Look&, u32* dots, u32* shares) override { for (int i = 0; i < 4; i++) dots[i] = put(float(i)), shares[i] = put(i == 3 ? .4f : .2f); }
    u32 memory(u32 a) override { u32 x = 0, at = v[a] & ~3u; if (at + 4 <= blocks.size()) std::memcpy(&x, &blocks[at], 4); return put(x); }
    std::map<u32, u32> mine;
    u32 own(u32 n) override { return put(mine[v[n] % OWN]); }
    void own(u32 n, u32 x) override { mine[v[n] % OWN] = v[x]; }
    void loop_begin() override {}
    bool loop_end(u32 c) override { return v[c] && ++rounds < 100000; }
    void kill(u32 c) override { killed |= !c || v[c]; }
};
