// SPDX-License-Identifier: GPL-3.0-or-later
// The encodings are from the Vita Development Wiki's SGX543 page (CC BY), filled in where it leaves gaps
// by studying public shaders beside their source. tests/shaders checks the results.
#include "usse.h"
#include <algorithm>
#include <array>
#include <map>

namespace usse {
#include "constants.inc"

struct Operand { Bank bank = Bank::R; u32 n = 0, index = 0; }; // index: 1 or 2 if one of those is to be added, in pairs of registers. // n in single registers, or in whole ones for I and Const
using F1 = Builder::F1; using F2 = Builder::F2; using Cmp = Builder::Cmp;
using Swizzle = std::array<u8, 4>;                  // 0-3 x y z w, 4 zero, 5 one, 6 two, 7 a half

// Swizzles written as they're usually read.
static constexpr Swizzle S(const char* s) {
    Swizzle r{};
    for (int i = 0; i < 4; i++) { char c = s[i]; r[size_t(i)] = c == 'x' ? 0 : c == 'y' ? 1 : c == 'z' ? 2 : c == 'w' ? 3 : c == '0' ? 4 : c == '1' ? 5 : c == '2' ? 6 : 7; }
    return r;
}
static const Swizzle VEC4[16] = {S("xxxx"), S("yyyy"), S("zzzz"), S("wwww"), S("xyzw"), S("yzww"), S("xyzz"), S("xxyz"), S("xyxy"), S("xywz"), S("zxyw"), S("zwzw"), S("yzxz"), S("xxyy"), S("xzww"), S("xyz1")};
// The rest of those for four channels, as a real Vita has them (tests/questions)
static const Swizzle MORE4[16] = {S("yzxw"), S("zwxy"), S("xzwy"), S("yyww"), S("wyzw"), S("wzwz"), S("xyzx"), S("zzww"), S("xwzx"), S("yyyx"), S("yyyz"), S("xzyw"), S("xxxy"), S("zyxw"), S("yyzz"), S("zzzy")};
static const Swizzle VEC3[32] = {
    S("xxxx"), S("yyyx"), S("zzzx"), S("wwwx"), S("xyzx"), S("yzwx"), S("xxyx"), S("xyxx"), S("yyxx"), S("yyzx"), S("zxyx"), S("xzyx"), S("yzxx"), S("zyxx"), S("zzyx"), S("xy1x"),
    S("xyyx"), S("yxyx"), S("xxzx"), S("yxxx"), S("xy0x"), S("x10x"), S("000x"), S("111x"), S("hhhx"), S("222x"), S("x00x"), S("xyzx"), S("xyzx"), S("xyzx"), S("xyzx"), S("xyzx")};

struct Translator {
    Builder& b; bool secondary; u64 w = 0; V pred = 0; bool has_pred = false;
    enum : u32 { SRC2, SRC1, SRC0, DEST };
    // How a repeated instruction steps through registers: for each source and the destination, either an
    // amount to add each time, or (where `listed`) four 2-bit offsets, one for each time round.
    std::array<u8, 4> steps{1, 1, 1, 1}; u32 listed = 0;
    // How much further along the first source is than it says, in registers: some instructions can only name the first 64. (Doki-Doki Universe)
    u32 further = 0;
    bool reads_memory = false; const std::map<u32, u32>* samplers = nullptr;       // which texture each group of secondary registers describes
    // Forward branches don't really jump: everything between is carried out with its results thrown away for whoever
    // jumped. Each has a flag (kept with the predicates, after the real ones) that's set by jumping and cleared on landing.
    // Backward ones are loops, found before starting. Leaving a loop early is a forward jump past its end.
    struct Skip { size_t to; u32 flag; };
    size_t at = 0; std::vector<Skip> skips; V live = 0; bool guarded = false, stale = false;
    void settle() {                                      // before each instruction
        for (size_t i = 0; i < skips.size();) if (skips[i].to <= at) { b.store_pred(skips[i].flag, never()); skips.erase(skips.begin() + std::ptrdiff_t(i)); stale = true; } else i++;
        if (!stale) return;
        guarded = !skips.empty(); stale = false;
        for (size_t i = 0; i < skips.size(); i++) { V n = b.logic_not(b.load_pred(skips[i].flag)); live = i ? b.logic_and(live, n) : n; }
    }
    V either_of(V x, V y) { return b.logic_not(b.logic_and(b.logic_not(x), b.logic_not(y))); }
    V always() { return b.compare_int(Cmp::Eq, b.constant(0), b.constant(0)); }
    V never() { return b.compare_int(Cmp::Ne, b.constant(0), b.constant(0)); }
    // Whether this instruction counts: its own predicate, and not having been jumped over. False if it always does.
    bool condition(V& c) { if (has_pred && guarded) c = b.logic_and(pred, live); else if (has_pred) c = pred; else if (guarded) c = live; return has_pred || guarded; }
    Operand along(Operand o) const { if (o.bank == Bank::PA || o.bank == Bank::SA || o.bank == Bank::R) o.n += further; return o; }
    Operand advance(Operand o, u32 slot, u32 i, u32 unit = 2) const {
        if (o.bank == Bank::Const || o.bank == Bank::Imm) return o;
        i32 k = listed >> slot & 1 ? steps[slot] >> (i * 2) & 3 : i32(i) * i8(steps[slot]);
        o.n = u32(i32(o.n) + k * i32(o.bank == Bank::I ? 1 : unit)); return slot == SRC1 ? along(o) : o;
    }

    u32 f(int hi, int lo) const { return u32(w >> lo) & ((1u << (hi - lo + 1)) - 1); }   // bits of the low word
    u32 h(int hi, int lo) const { return f(hi + 32, lo + 32); }                           // and the high one
    bool hb(int n) const { return h(n, n); }
    [[noreturn]] void unknown(const char* what) const { throw Error(fmt("shader instruction %08x %08x: %s isn't handled yet", u32(w >> 32), u32(w), what)); }

    // While the secondary program runs, "primary" registers are the ones the main program knows as secondary.
    Bank main(Bank k) const { return secondary && k == Bank::PA ? Bank::SA : k; }
    // Registers in pairs, 6-bit numbers; the last four are the internal ones, unless `internal` says otherwise.
    Operand source(u32 bank, bool alt, u32 n) const {
        if (alt) { if (bank == 1) return {Bank::Const, n}; if (bank == 2) return {Bank::Imm, n}; if (bank == 3) unknown("an operand from elsewhere"); return {main(Bank(n >> 4)), (n & 7) * 2, 1 + (n >> 3 & 1)}; }
        if (bank == 0 && n >= 60) return {Bank::I, n - 60};
        return {main(Bank(bank)), n * 2};
    }
    Operand dest(u32 bank, bool alt, u32 n) const {
        if (alt) { if (bank == 0) return {Bank::SA, n * 2}; unknown("an indexed destination"); }
        if (bank == 3) unknown("an indexed destination");
        if (bank == 0 && n >= 60) return {Bank::I, n - 60};
        return {main(Bank(bank)), n * 2};
    }
    // The same with 7-bit numbers, `unit` registers apart.
    Operand source7(u32 bank, bool alt, u32 n, u32 unit) const {
        if (alt) { if (bank == 1) return {n > 63 ? Bank::Special : Bank::Const, n & 63}; if (bank == 2) return {Bank::Imm, n}; if (bank == 3) unknown("an operand from elsewhere"); return {main(Bank(n >> 5)), (n & 15) * unit, 1 + (n >> 4 & 1)}; }
        if (bank == 0 && n >= 124) return {Bank::I, n - 124};
        return {main(Bank(bank)), n * unit};
    }
    Operand dest7(u32 bank, bool alt, u32 n, u32 unit) const {
        if (alt) { if (bank == 0) return {Bank::SA, n * unit}; if (bank == 2 && (n == 1 || n == 2)) return {Bank::Index, n}; unknown("an indexed destination"); }
        if (bank == 3) unknown("an indexed destination");
        if (bank == 0 && n >= 124) return {Bank::I, n - 124};
        return {main(Bank(bank)), n * unit};
    }

    V num(float v) { u32 u; std::memcpy(&u, &v, 4); return b.as_float(b.constant(u)); }
    // One channel, as a float. Channels 4-7 are constants.
    V read(const Operand& o, u32 c, bool half) {
        if (c >= 4) { static const float k[] = {0, 1, 2, .5f}; return num(k[c - 4]); }
        switch (o.bank) {
        case Bank::I: return b.as_float(b.load(Bank::I, o.n * 4 + c));
        case Bank::Const: return b.as_float(b.constant(half ? CONST16[c][o.n] : CONST32[c & 1][o.n]));
        case Bank::Imm: return num(float(o.n));
        case Bank::Special: unknown("one of the hardware's own registers");
        default: if (o.index) { V r = b.load_from(o.bank, o.n + (half ? c / 2 : c), b.u2(Builder::U2::Shl, b.u2(Builder::U2::And, b.load(Bank::Index, o.index), b.constant(0xFFFF)), b.constant(1))); return half ? b.half(r, c & 1) : b.as_float(r); }
            return half ? b.half(b.load(o.bank, o.n + c / 2), c & 1) : b.as_float(b.load(o.bank, o.n + c));
        }
    }
    V source_mod(V v, bool abs, bool neg) { if (abs) v = b.f1(F1::Abs, v); return neg ? b.f1(F1::Neg, v) : v; }
    void put(Bank bank, u32 n, V bits) { V c; b.store(bank, n, condition(c) ? b.select(c, bits, b.load(bank, n)) : bits); }
    // Values for the channels in `mask`, written together, so that a destination can also be a source.
    void write(const Operand& o, u32 mask, const V* v, bool half) {
        if (o.bank == Bank::I) { for (u32 c = 0; c < 4; c++) if (mask >> c & 1) put(Bank::I, o.n * 4 + c, b.as_bits(v[c])); return; }
        if (!half) { for (u32 c = 0; c < 4; c++) if (mask >> c & 1) put(o.bank, o.n + c, b.as_bits(v[c])); return; }
        for (u32 r = 0; r < 2; r++) {
            u32 m = mask >> (r * 2) & 3; if (!m) continue;
            V old = m == 3 ? 0 : b.load(o.bank, o.n + r);
            put(o.bank, o.n + r, b.halves(m & 1 ? v[r * 2] : b.half(old, 0), m & 2 ? v[r * 2 + 1] : b.half(old, 1)));
        }
    }

    void predicate3(u32 p) {
        has_pred = p != 0;
        if (!p) return;
        if (p == 7) unknown("a per-channel predicate");
        pred = b.load_pred((p - 1) & 3); if (p >= 5) pred = b.logic_not(b.load_pred(p - 5)); // p0-p3, then not p0, not p1
    }
    void predicate_group(u32 p) { // in groups 0x08 to 0x18: p0-p2, then not p0-p2
        has_pred = p != 0;
        if (!p) return;
        if (p == 7) unknown("a per-channel predicate");
        pred = p <= 3 ? b.load_pred(p - 1) : b.logic_not(b.load_pred(p - 4));
    }

    // ---- 0x00: multiply-add, two channels of 32 bits or four of 16
    void mad2() {
        bool half = hb(26); u32 p = h(25, 24);
        has_pred = p != 0; if (p == 3) unknown("a per-channel predicate");
        if (p) { pred = b.load_pred(0); if (p == 2) pred = b.logic_not(pred); }
        Operand d = dest(h(1, 0), hb(19), f(27, 22));
        Operand s1 = source(hb(2) ? 2 : 0, false, f(17, 12)), s2 = source(f(31, 30), hb(17), f(11, 6)), s3 = source(f(29, 28), hb(16), f(5, 0));
        static const Swizzle A32[4] = {S("xyzw"), S("yzxw"), S("xyww"), S("zwxy")}, B32[4] = {S("xyzw"), S("xyyz"), S("yyww"), S("wyzw")}, C32[4] = {S("xyzw"), S("xzww"), S("xxyz"), S("xyzz")};
        auto pick = [](bool alt, u32 k, const Swizzle* t) { return alt ? t[k] : Swizzle{u8(k), u8(k), u8(k), u8(k)}; };
        Swizzle z1 = pick(hb(21), f(19, 18), A32), z2 = pick(hb(12), f(21, 20), B32), z3 = pick(hb(15), h(14, 13), C32);
        u32 mask = half ? (hb(7) ? 3 : 0) | (hb(9) ? 12 : 0) : h(10, 7); V r[4]{};
        for (u32 c = 0; c < 4; c++) if (mask >> c & 1)
            r[c] = b.mad(source_mod(read(s1, z1[c], half), hb(18), false), source_mod(read(s2, z2[c], half), hb(6), hb(5)), source_mod(read(s3, z3[c], half), hb(4), hb(3)));
        write(d, mask, r, half);
    }

    // ---- 0x08 and 0x10: two-operand arithmetic, 32 and 16 bits
    void arithmetic(bool half) {
        predicate_group(h(26, 24));
        Operand d = dest(h(1, 0), hb(19), f(27, 22)), s1 = source(f(31, 30), hb(17), f(11, 6)), s2 = source(f(29, 28), hb(16), f(5, 0));
        Swizzle z1{u8(f(17, 15)), u8(f(20, 18)), u8(h(3, 2) << 1 | f(21, 21)), u8(h(22, 21) << 1 | u32(hb(18)))};
        Swizzle z2 = VEC4[h(15, 12)];
        u32 mask = h(10, 7), op = f(14, 12); V r[4]{};
        auto a = [&](u32 c) { return source_mod(read(s1, z1[c], half), hb(6), hb(5)); };
        auto e = [&](u32 c) { return source_mod(read(s2, z2[c], half), hb(4), false); };
        if (op == 7) {
            V sum = b.f2(F2::Mul, a(0), e(0)); for (u32 c = 1; c < 4; c++) sum = b.mad(a(c), e(c), sum);
            for (auto& x : r) x = sum;
        } else for (u32 c = 0; c < 4; c++) if (mask >> c & 1) switch (op) {
            case 0: r[c] = b.f2(F2::Mul, a(c), e(c)); break;
            case 1: r[c] = b.f2(F2::Add, a(c), e(c)); break;
            case 2: r[c] = b.f2(F2::Add, a(c), b.f1(F1::Neg, b.f1(F1::Floor, e(c)))); break;
            case 3: r[c] = b.f1(F1::Dx, a(c)); break;
            case 4: r[c] = b.f1(F1::Dy, a(c)); break;
            case 5: r[c] = b.f2(F2::Min, a(c), e(c)); break;
            case 6: r[c] = b.f2(F2::Max, a(c), e(c)); break;
        }
        write(d, mask, r, half);
    }

    // ---- 0x18: dot product, and multiply-add with internal registers
    void vector() {
        predicate_group(h(26, 24));
        Operand d = dest(h(1, 0), hb(19), f(27, 22)), s1 = source(f(31, 30), hb(17), f(5, 0)), s2{Bank::I, f(29, 28)};
        u32 mask = h(10, 7); bool four = hb(20);
        if (hb(21)) { for (u32 i = 0; i <= h(13, 12); i++) vector_one(advance(d, DEST, i), advance(s1, SRC1, i, 4), s2, mask, four); return; }
        // A sum goes to one register (or one part of an internal one after another), and what it's of comes from four. Either the ordinary operand
        // moves on by four; or it does so by the steps that have been set; or it stays, and the internal one moves on.
        const u32 how = h(16, 15);
        for (u32 i = 0; i <= h(13, 12); i++) {
            Operand from = s1, with = s2; u32 on = i;
            if (how == 3) { from = advance(s1, SRC1, i); on = advance(Operand{Bank::PA, 0}, DEST, i, 1).n; } else if (how == 1) with.n += i; else from.n += i * (s1.bank == Bank::I ? 1 : 4);
            if (d.bank != Bank::I) { Operand to = d; to.n += on; vector_one(to, from, with, mask, four); continue; }
            Operand to = d; u32 m = mask << on; while (m > 15) { m >>= 4; to.n++; } vector_one(to, from, with, m, four);
        }
    }
    void vector_one(Operand d, Operand s1, Operand s2, u32 mask, bool four) {
        V r[4]{};
        if (hb(21)) {
            Operand s3{Bank::I, f(13, 12)};
            u32 k1 = f(10, 6), k2 = u32(hb(2)) << 4 | f(21, 18), k3 = u32(hb(22)) << 4 | f(17, 14);
            auto table = [&](u32 k) { return !four ? VEC3[k] : k < 16 ? VEC4[k] : MORE4[k - 16]; };
            Swizzle z1 = table(k1), z2 = table(k2), z3 = table(k3);
            for (u32 c = 0; c < 4; c++) if (mask >> c & 1)
                r[c] = b.mad(source_mod(read(s1, z1[c], false), hb(5), hb(6)), source_mod(read(s2, z2[c], false), hb(14), false), source_mod(read(s3, z3[c], false), hb(3), hb(4)));
        } else {
            Swizzle z1{u8(f(8, 6)), u8(f(11, 9)), u8(f(14, 12)), u8(f(17, 15))}, z2 = four ? VEC4[f(21, 18)] : VEC3[f(21, 18)];
            V sum = 0;
            for (u32 c = 0; c < (four ? 4u : 3u); c++) {
                V x = source_mod(read(s1, z1[c], false), hb(5), hb(6)), y = source_mod(read(s2, z2[c], false), hb(14), false);
                sum = c ? b.mad(x, y, sum) : b.f2(F2::Mul, x, y);
            }
            for (auto& x : r) x = sum;
        }
        write(d, mask, r, false);
    }

    // ---- 0x20 and 0x28: two operations at once, on three or four channels. They share one ordinary register (N) and
    // three internal ones, the first operation having its pick and the second taking what's left. One answer goes to an
    // internal register and the other to an ordinary one (or, with a high enough number, internal too).
    enum Pair : u32 { Mad, Dot, Squares, Mul, Add, Mov, Rsq, Rcp, Mad2, Add2, Mul2, Subflr, Exp, Log };
    static u32 wants(u32 op) { switch (op) { case Mad: case Mad2: return 3; case Dot: case Mul: case Add: case Add2: case Mul2: case Subflr: return 2; default: return 1; } }
    void compute(u32 op, const V (*s)[4], u32 channels, V* r) {
        auto all = [r](V v) { for (u32 c = 0; c < 4; c++) r[c] = v; };
        auto dot = [&](const V* x, const V* y) { V sum = b.f2(F2::Mul, x[0], y[0]); for (u32 c = 1; c < channels; c++) sum = b.mad(x[c], y[c], sum); return sum; };
        for (u32 c = 0; c < 4; c++) switch (op) {
            case Mad: case Mad2: r[c] = b.mad(s[0][c], s[1][c], s[2][c]); break;
            case Mul: case Mul2: r[c] = b.f2(F2::Mul, s[0][c], s[1][c]); break;
            case Add: case Add2: r[c] = b.f2(F2::Add, s[0][c], s[1][c]); break;
            case Mov: r[c] = s[0][c]; break;
            default: break;
        }
        switch (op) {
        case Dot: return all(dot(s[0], s[1])); case Squares: return all(dot(s[0], s[0]));
        case Rsq: return all(b.f1(F1::Rsq, s[0][0])); case Rcp: return all(b.f1(F1::Rcp, s[0][0]));
        case Exp: return all(b.f1(F1::Exp2, s[0][0])); case Log: return all(b.f1(F1::Log2, s[0][0]));
        case Subflr: for (u32 c = 0; c < 4; c++) r[c] = b.f2(F2::Add, s[0][0], b.f1(F1::Neg, b.f1(F1::Floor, s[1][0]))); return;
        }
    }
    void pair() {
        bool four = hb(27), half = hb(21), to_register = hb(10); u32 p = h(25, 24);
        has_pred = p != 0; if (p == 3) unknown("a per-channel predicate");
        if (p) { pred = b.load_pred(0); if (p == 2) pred = b.logic_not(pred); }
        u32 first = h(14, 12) + (!four && hb(22) ? 8 : 0), second = f(20, 18) + (hb(11) ? 8 : 0), sel = f(17, 16);
        if (first > Log || second > Log || second == Mad || (second == Mad2 && wants(first) != 1)) unknown("this pair of operations"); // (there are four things to go round)
        static const Swizzle MORE[16] = {S("xyyx"), S("yxyx"), S("xxzx"), S("yxxx"), S("xy0x"), S("x10x"), S("xzyx"), S("yzxx"), S("zyxx"), S("zzyx"), S("xy1x"), S("xyzx"), S("xyzx"), S("xyzx"), S("xyzx"), S("xyzx")};
        auto swizzle = [&](u32 k) -> Swizzle {
            if (k >= 12 && k < 16) { u8 v = u8(k == 12 ? 4 : k == 13 ? 7 : k == 14 ? 5 : 6); return {v, v, v, v}; }
            if (four) return k < 12 ? VEC4[k] : k < 27 ? MORE4[k - 16] : VEC4[k - 16]; // (the last five are the ones that the constants are in the place of)
            return k < 16 ? VEC3[k] : MORE[k - 16]; };
        // Where one channel is all that's wanted, the ordinary register's number counts single ones.
        u32 user = sel < std::min(wants(first), 3u) ? first : second; auto single = [](u32 op) { return op == Rsq || op == Rcp || op >= Mad2; }; bool one = single(user);
        Operand n = source7(f(31, 30), false, f(6, 0), one ? 1 : 2);
        bool absolute = sel == 0 && first >= Mov && first <= Rcp && f(14, 14) && wants(second) < 2;
        enum { N, A, B, C }; V src[4][4]; bool alone = wants(first) == 1 && wants(second) < 3; Swizzle zn = swizzle(h(19, 16) | u32(alone && !four && f(15, 15)) << 4), za = swizzle(h(9, 6)), zb = swizzle(u32(hb(20)) << 4 | h(5, 2));
        for (u32 c = 0; c < 4; c++) {
            src[N][c] = source_mod(read(n, zn[c], half), absolute, hb(15));
            src[A][c] = read({Bank::I, f(11, 10)}, za[c], false);
            src[B][c] = source_mod(read({Bank::I, f(13, 12)}, zb[c], false), false, hb(26));
            src[C][c] = read({Bank::I, f(15, 14)}, c, false);
        }
        static const u8 PICK[4][3] = {{N, B, C}, {A, N, C}, {A, B, N}, {A, B, C}};
        u32 channels = four ? 4 : 3, left = 15; V in[3][4], r1[4], r2[4];
        // An operation on one thing takes the one that's named; or, with 3, always i2.
        if (wants(first) == 1) { static const u8 ONE[4] = {N, A, B, A}; u32 k = ONE[sel]; left &= ~(1u << k); if (sel == 3) for (u32 c = 0; c < 4; c++) in[0][c] = read({Bank::I, 2}, c, false); else std::copy(src[k], src[k] + 4, in[0]); }
        else for (u32 i = 0; i < wants(first); i++) { u32 k = PICK[sel][i]; std::copy(src[k], src[k] + 4, in[i]); left &= ~(1u << k); }
        compute(first, in, channels, r1);
        static const u8 REST[4] = {A, N, B, C}; u32 i = 0;
        for (u32 k : REST) if (left >> k & 1 && i < wants(second)) std::copy(src[k], src[k] + 4, in[i++]);
        if (i < wants(second)) unknown("this pair of operations");
        compute(second, in, channels, r2);
        u32 other = to_register ? first : second; bool scalar = other == Dot || other == Squares || single(other);
        Operand to = dest7(h(1, 0), false, f(27, 21), scalar ? 1 : 2); // the same goes for where an answer's put
        write({Bank::I, f(29, 28)}, f(9, 7) | u32(four && hb(22)) << 3, to_register ? r2 : r1, false);
        write(to, to.bank == Bank::I ? (four ? 15 : 7) : scalar ? 1 : half ? 15 : 3, to_register ? r1 : r2, half && to.bank != Bank::I);
    }

    // ---- 0x30: reciprocal, reciprocal square root, logarithm, exponential
    void function() {
        predicate3(h(26, 24));
        u32 type = h(22, 21), from = h(8, 7), op = h(10, 9);
        if (type > 1 || from > 1) unknown("fixed-point maths");
        // `from`: 0 is 32-bit, 1 is 16-bit
        Operand d = dest7(h(1, 0), hb(19), f(27, 21), 2), s = source7(f(31, 30), hb(17), f(13, 7), 2);
        V x = source_mod(read(s, h(4, 3), from == 1), hb(6), hb(5));
        V y = b.f1(op == 0 ? F1::Rcp : op == 1 ? F1::Rsq : op == 2 ? F1::Log2 : F1::Exp2, x), r[4] = {y, y, y, y};
        write(d, f(3, 0), r, type == 1);
    }

    // ---- 0x38: move, or choose between two by comparing a third with zero
    void move() {
        predicate3(h(26, 24));
        u32 kind = h(15, 14), type = h(10, 8), reps = h(13, 12) + 1, test = u32(hb(22)) << 1 | u32(hb(7));
        if (kind == 3) unknown("a move of this kind");
        bool half = type == 4, whole = type == 5; // f16 and f32
        if (type == 2) return move_whole(kind, test, reps);
        if (!half && !whole) unknown("a move of this type");
        Operand d = dest(h(1, 0), hb(19), f(23, 18)), s = source(f(31, 30), hb(17), f(11, 6)), s0{}, s2{};
        Swizzle z = VEC4[h(6, 3)]; u32 mask = f(27, 24);
        if (kind) { s0 = source(hb(2) ? 2 : 0, false, f(17, 12)); s2 = source(f(29, 28), hb(16), f(5, 0)); }
        for (u32 i = 0; i < reps; i++) {
            Operand di = advance(d, DEST, i), si = advance(s, SRC1, i), ti = advance(s0, SRC0, i); V r[4]{}, bytes = 0;
            if (kind == 2) { if (ti.bank == Bank::I) ti.n *= 4; bytes = register_bits(ti); } // a byte for each channel, as a mask leaves them
            // 16-bit values move in pairs, except in the internal registers.
            u32 m = di.bank == Bank::I ? mask : half ? (mask & 1 ? 3u : 0) | (mask & 4 ? 12u : 0) : mask & 3;
            for (u32 c = 0; c < 4; c++) if (m >> c & 1) {
                r[c] = read(si, z[c], half);
                if (kind) {
                    static const Cmp HOW[] = {Cmp::Eq, Cmp::Ne, Cmp::Lt, Cmp::Le};
                    V yes = kind == 2 ? byte_is(bytes, c, HOW[test]) : b.compare(HOW[test], read(ti, c, half), num(0));
                    r[c] = b.select(yes, r[c], read(advance(s2, SRC2, i), z[c], half));
                }
            }
            write(di, m, r, half);
        }
    }
    V byte_is(V bytes, u32 c, Cmp how) { V x = b.u2(Builder::U2::Asr, b.u2(Builder::U2::Shl, bytes, b.constant(24 - c * 8)), b.constant(24)); return b.compare_int(how, x, b.constant(0)); }
    void move_whole(u32 kind, u32 test, u32 reps) { // whole numbers, a single register each
        auto single = [](Operand o) { if (o.bank == Bank::I) o.n *= 4; else if (o.bank != Bank::Const && o.bank != Bank::Imm) o.n /= 2; return o; };
        Operand d = single(dest(h(1, 0), hb(19), f(23, 18))), s = single(source(f(31, 30), hb(17), f(11, 6))), s0 = single(source(hb(2) ? 2 : 0, false, f(17, 12))), s2 = single(source(f(29, 28), hb(16), f(5, 0)));
        static const Cmp HOW[] = {Cmp::Eq, Cmp::Ne, Cmp::Lt, Cmp::Le};
        for (u32 i = 0; i < reps; i++) {
            V x = register_bits(advance(s, SRC1, i, 1));
            if (kind) { V t = register_bits(advance(s0, SRC0, i, 1)); x = b.select(kind == 2 ? byte_is(t, 0, HOW[test]) : b.compare_int(HOW[test], t, b.constant(0)), x, register_bits(advance(s2, SRC2, i, 1))); }
            Operand to = advance(d, DEST, i, 1); put(to.bank, to.n, x);
        }
    }

    // ---- 0x40: convert between number formats
    void pack() {
        predicate3(h(26, 24));
        u32 from = h(11, 9), to = h(8, 6), mask = h(5, 2);
        enum { U8, S8, O8, U16, S16, F16, F32, C10 };
        if (from == O8 || to == O8 || from == C10 || to == C10) unknown("a conversion of this type");
        bool scale = f(18, 18);                              // whole numbers stand for 0 to 1, or -1 to 1
        Operand d = dest7(h(1, 0), hb(19), f(27, 21), 1), s1 = source(f(31, 30), hb(17), f(13, 8)), s2 = source(f(29, 28), hb(16), f(6, 1));
        for (u32 i = 0; i <= h(14, 12); i++) { single_source = advance(source7(f(31, 30), hb(17), f(13, 7), 1), SRC1, i, 1); pack_one(advance(d, DEST, i, 1), advance(s1, SRC1, i), advance(s2, SRC2, i), from, to, mask, scale); }
    }
    Operand single_source;
    void pack_one(Operand d, Operand s1, Operand s2, u32 from, u32 to, u32 mask, bool scale) {
        enum { U8, S8, O8, U16, S16, F16, F32, C10 };
        u32 pick[4] = {f(7, 7) << 1 | f(0, 0), f(17, 16), f(15, 14), f(20, 19)}; if (from != F32) pick[0] = f(7, 7) << 1 | f(1, 0); if (from == F16 && s1.bank == Bank::I) pick[0] = f(1, 0);
        u32 nth = 0;                                         // bytes are picked by the first channels there are, not by their own places
        auto limit = [](u32 t) { return t == U8 ? 255.f : t == S8 ? 127.f : t == U16 ? 65535.f : 32767.f; };
        auto wide = [](u32 t) { return t == U16 || t == S16; };
        auto neg = [](u32 t) { return t == S8 || t == S16; };
        V r[4]{};
        for (u32 c = 0; c < 4; c++) if (mask >> c & 1) {
            u32 k = pick[to == F32 || to == F16 || (from != F32 && from != F16) ? c : nth++];
            if (from == F32) { const Operand& s = k < 2 || s1.bank == Bank::I ? s1 : s2; r[c] = read(s, s.bank == Bank::I ? k : k & 1, false); continue; }
            if (from == F16) { r[c] = read(s1, k, true); continue; }
            u32 bits = wide(from) ? 16 : 8, per = 32 / bits; Operand part = s1;
            if (bits == 8) { u32 first = f(1, 0); part = single_source; k = nth == 0 ? first : pick[to == U8 || to == S8 ? nth : c]; nth++; }
            if (part.bank == Bank::I) part.n *= 4;
            if (part.bank != Bank::Imm) part.n += k / per;
            V raw = register_bits(part);
            raw = b.u2(Builder::U2::Shl, raw, b.constant(32 - bits - k % per * bits));
            raw = b.u2(neg(from) ? Builder::U2::Asr : Builder::U2::Shr, raw, b.constant(32 - bits));
            r[c] = b.from_int(raw, neg(from));
            if (scale) r[c] = b.f2(F2::Mul, r[c], num(1.f / limit(from)));
        }
        if (to == F32 || to == F16) return write(d, mask, r, to == F16);
        if (d.bank == Bank::I) d.n *= 4;
        u32 bits = wide(to) ? 16 : 8, per = 32 / bits;
        for (u32 reg = 0; reg * per < 4; reg++) {
            u32 m = 0; V sum = b.constant(0);
            for (u32 c = reg * per; c < std::min(4u, (reg + 1) * per); c++) if (mask >> c & 1) {
                float top = limit(to); V x = scale ? b.f2(F2::Mul, r[c], num(top)) : r[c];
                x = b.f2(F2::Min, b.f2(F2::Max, x, num(neg(to) ? (scale ? -top : -top - 1) : 0)), num(top));
                x = b.f1(F1::Round, x);                      // whole numbers are always rounded to the nearest
                u32 ones = bits == 32 ? ~0u : (1u << bits) - 1, sh = c % per * bits;
                sum = b.u2(Builder::U2::Or, sum, b.u2(Builder::U2::Shl, b.u2(Builder::U2::And, b.to_int(x, neg(to)), b.constant(ones)), b.constant(sh)));
                m |= ones << sh;
            }
            if (!m) continue;
            if (m != ~0u) sum = b.u2(Builder::U2::Or, sum, b.u2(Builder::U2::And, b.load(d.bank, d.n + reg), b.constant(~m)));
            put(d.bank, d.n + reg, sum);
        }
    }

    // ---- 0x50 to 0x68: bitwise and shifts, on whole registers. The compiler also moves single registers with an "or".
    void bitwise(u32 group) {
        predicate3(h(26, 24)); using U2 = Builder::U2;
        bool parts = hb(2);                                 // on the two halves of a register, each by itself
        bool other = hb(3); if (group == 0x0B && other) unknown("a bitwise instruction");
        Operand d = dest7(h(1, 0), hb(19), f(27, 21), 1), s = source7(f(31, 30), hb(17), f(13, 7), 1), e = source7(f(29, 28), hb(16), f(6, 0), 1);
        u32 reps = h(14, 12);
        // An internal register can only be meant whole here, so this must be its first part.
        for (Operand* o : {&d, &s, &e}) if (o->bank == Bank::I) { if (reps) unknown("a bitwise instruction"); o->n *= 4; }
        for (u32 i = 0; i <= reps; i++) {
            Operand to = advance(d, DEST, i, 1); V x = register_bits(advance(s, SRC1, i, 1)), y;
            if (e.bank == Bank::Imm) { u32 v = f(6, 0) | f(20, 14) << 7 | h(5, 4) << 14, r = h(10, 6); if (r) v = v << r | v >> (32 - r); y = b.constant(hb(11) ? ~v : v); if (group == 0x0A && other && !v && !hb(11)) { put(to.bank, to.n, x); continue; } }
            else { y = register_bits(advance(e, SRC2, i, 1)); if (h(10, 6)) unknown("a turned operand"); if (hb(11)) y = b.u2(U2::Xor, y, b.constant(~0u)); }
            u32 what = group == 0x0A ? (other ? 1 : 0) : group == 0x0B ? 2 : group == 0x0C ? (other ? 5 : 3) : other ? 7 : 4;
            if (!parts || what < 3) { put(to.bank, to.n, bit_op(what, x, y)); continue; }
            if (what == 5) unknown("a bitwise instruction on parts");
            V k = b.constant(16), ones = b.constant(0xFFFF), by = b.u2(U2::And, y, ones), by2 = e.bank == Bank::Imm ? by : b.u2(U2::Shr, y, k);
            V l = what == 3 ? b.u2(U2::And, x, ones) : b.u2(what == 7 ? U2::Asr : U2::Shr, b.u2(U2::Shl, x, k), k), u = b.u2(what == 7 ? U2::Asr : U2::Shr, x, k);
            put(to.bank, to.n, b.u2(U2::Or, b.u2(U2::And, bit_op(what, l, by), ones), b.u2(U2::Shl, bit_op(what, u, by2), k)));
        }
    }
    V register_bits(const Operand& o) { if (o.index) return b.load_from(o.bank, o.n, b.u2(Builder::U2::And, b.load(Bank::Index, o.index), b.constant(0xFFFF))); // (an index counts whatever the operand's made of: here, single registers)
        if (o.bank == Bank::Special) { if (o.n == 17 || o.n == 45) return b.constant(0); if (o.n != 16) unknown("one of the hardware's own registers"); return b.front_facing(); } /* 17 and 45: which part of the chip this is on */ if (o.bank == Bank::Imm) return b.constant(o.n); if (o.bank == Bank::Const) return b.constant(CONST32[0][o.n]); return b.load(o.bank, o.n); }
    // Numbered as in a test: and, or, xor, shift left, shift right, turn left, -, shift right keeping the sign
    V bit_op(u32 op, V x, V y) {
        using U2 = Builder::U2; V n31 = b.constant(31);
        if (op < 3) return b.u2(op == 0 ? U2::And : op == 1 ? U2::Or : U2::Xor, x, y);
        V by = b.u2(U2::And, y, n31);
        if (op == 5) return b.u2(U2::Or, b.u2(U2::Shl, x, by), b.u2(U2::Shr, x, b.u2(U2::And, b.u2(U2::Add, b.u2(U2::Xor, by, b.constant(~0u)), b.constant(1)), n31)));
        V big = b.compare_int(Cmp::Ne, b.u2(U2::Shr, y, b.constant(5)), b.constant(0)); // 32 or more isn't taken as a remainder: everything's shifted out
        if (op == 7) return b.u2(U2::Asr, x, b.select(big, n31, by));
        return b.select(big, b.constant(0), b.u2(op == 3 ? U2::Shl : U2::Shr, x, by));
    }

    // ---- 0x48: add or subtract, and set a predicate from what the answer's like
    // Whatever is being tested, for one channel, and how it compares with nothing.
    enum { FLOATS, WHOLE, BYTES, BITS };
    struct Tested { V a, z, value; };
    Tested tested(u32 kind, u32 op, const Operand& s1, const Operand& s2, u32 ch) {
        using U2 = Builder::U2; u32 sign = h(11, 10), zero = h(9, 8); if (sign == 3 || zero == 3 || (!sign && !zero)) unknown("a test of nothing");
        if (kind == FLOATS) {
            bool half = !hb(15); V x = source_mod(read(s1, ch, half), false, hb(18)), y = read(s2, hb(14) ? 0 : ch, half), n = num(0), r; // (or the second's first channel against each)
            switch (op) { case 2: r = b.f2(F2::Add, x, y); break; case 14: r = b.f2(F2::Add, x, b.f1(F1::Neg, y)); break; case 13: r = b.f2(F2::Mul, x, y); break; case 9: r = b.f2(F2::Min, x, y); break; case 10: r = b.f2(F2::Max, x, y); break; default: unknown("a test of this kind"); }
            return {sign ? b.compare(sign == 1 ? Cmp::Lt : Cmp::Ge, r, n) : 0, zero ? b.compare(zero == 1 ? Cmp::Eq : Cmp::Ne, r, n) : 0, b.as_bits(r)};
        }
        if (hb(18)) unknown("a test of this kind");
        V x = register_bits(s1), y = register_bits(s2), r, n = b.constant(0);
        auto low = [&](V v, u32 bits, bool is_signed) { V k = b.constant(32 - bits); return b.u2(is_signed ? U2::Asr : U2::Shr, b.u2(U2::Shl, v, k), k); };
        auto minus = [&](V v) { return b.u2(U2::Add, b.u2(U2::Xor, v, b.constant(~0u)), b.constant(1)); };
        if (kind == BITS) { if (op > 7 || op == 6) unknown("a test of this kind"); r = bit_op(op, x, y); }
        else if (kind == BYTES) { if (op != 8 || ch) unknown("a test of this kind"); r = b.u2(U2::Add, low(x, 8, false), minus(low(y, 8, false))); }
        else if (op == 12 || op == 13) r = b.u2(U2::Add, x, y);
        else if (op == 14 || op == 15) r = b.u2(U2::Add, x, minus(y));
        else if (op == 7 || op == 10) r = b.u2(U2::Add, low(x, 16, op == 7), minus(low(y, 16, op == 7)));
        else unknown("a test of this kind");
        // A difference can overflow, so where it's one of those the two are compared themselves.
        bool apart = kind == WHOLE && op == 14;
        return {sign ? b.compare_int(sign == 1 ? Cmp::Lt : Cmp::Ge, apart ? x : r, apart ? y : n) : 0, zero ? b.compare_int(zero == 1 ? Cmp::Eq : Cmp::Ne, r, n) : 0, r};
    }
    V either(const Tested& t) { return !h(11, 10) ? t.z : !h(9, 8) ? t.a : hb(7) ? b.logic_and(t.a, t.z) : b.logic_not(b.logic_and(b.logic_not(t.a), b.logic_not(t.z))); }
    void test() {
        predicate3(h(26, 24));
        u32 kind = f(19, 18), op = f(17, 14), ch = h(6, 4), unit = kind == FLOATS ? 2 : 1; if (ch > (kind == FLOATS ? 3u : 1u)) unknown("a test of this kind");
        Operand s1 = source7(f(31, 30), hb(17), f(13, 7), unit), s2 = source7(f(29, 28), hb(16), f(6, 0), unit); if (kind != FLOATS) for (Operand* o : {&s1, &s2}) if (o->bank == Bank::I) o->n *= 4;
        Tested t = tested(kind, op, s1, s2, ch); V yes = either(t);
        if (f(20, 20) && kind == FLOATS && !hb(15)) unknown("a test of halves that's kept");
        if (f(20, 20)) { Operand d = dest7(h(1, 0), hb(19), f(27, 21), unit); if (d.bank == Bank::I) d.n *= 4; if (ch) d.n += ch; put(d.bank, d.n, t.value); }
        decide(yes);
    }
    // ---- 0x78: the same, but the answer goes to a register, for each channel: every bit of a byte or of a register if so, and 0 if not; or 1.0 and 0.0
    void test_mask() {
        predicate3(h(26, 24));
        u32 kind = f(19, 18), op = f(17, 14), type = h(5, 4), unit = kind == FLOATS ? 2 : 1; bool four = kind == FLOATS; bool half = kind == FLOATS && !hb(15); if (type == 3 || (half && type == 1)) unknown("a mask of this kind");
        Operand s1 = source7(f(31, 30), hb(17), f(13, 7), unit), s2 = source7(f(29, 28), hb(16), f(6, 0), unit), d = dest7(h(1, 0), hb(19), f(27, 21), unit); s1 = along(s1); for (Operand* o : {&s1, &s2}) if (kind != FLOATS && o->bank == Bank::I) o->n *= 4;
        Operand whole = d; if (d.bank == Bank::I) d.n *= 4;
        V got[4], none = b.constant(0); for (u32 c = 0; c < (four ? 4u : 1u); c++) got[c] = either(tested(kind, op, s1, s2, c));
        if (half && type == 2) { V r[4]; for (u32 c = 0; c < 4; c++) r[c] = b.as_float(b.select(got[c], b.constant(0x3F800000), none)); write(whole, 15, r, true); return; }
        if (type != 0) { V all = b.constant(type == 2 && kind == FLOATS ? 0x3F800000 : ~0u); for (u32 c = 0; c < (four ? 4u : 1u); c++) got[c] = b.select(got[c], all, none); for (u32 c = 0; c < (four ? 4u : 1u); c++) put(d.bank, d.n + c, got[c]); return; }
        V sum = none; for (u32 c = 0; c < (four ? 4u : 1u); c++) { V part = b.select(got[c], b.constant(four ? 0xFFu << (c * 8) : ~0u), none); sum = c ? b.u2(Builder::U2::Or, sum, part) : part; }
        put(d.bank, d.n, sum);
    }

    // ---- 0x80: a sum of two products of bytes, colours and alpha apart. It's what programs that blend for themselves end with (Persona 4
    // Golden has five: normal, by the picture's own alpha, adding, taking away, and turning round), and how it works was read from those.
    // What becomes of alpha isn't certain: here it's that of what's being drawn; or for Ys VIII's, which multiplies the two, multiplied as well.
    void blend() {
        if (h(11, 11) && (h(14, 9) == 5 || h(14, 9) == 6)) return blend_onto();
        const bool both = !hb(20) && h(14, 9) == 4, over = hb(20) && h(14, 9) == 1 && hb(2); if (h(22, 21) || hb(18) || (h(14, 9) && !both && !over) || (hb(2) && !over) || (over && f(18, 18)) || !hb(23) || (!hb(20) && !both) || h(19, 16) || f(20, 19) || f(17, 17) || f(15, 14)) unknown("a sum of bytes"); // (16 comes with taking away, now and then; it's among those for alpha)
        predicate_short(); using U2 = Builder::U2;
        Operand d = dest7(h(1, 0), hb(19), f(27, 21), 1), s1 = source7(f(31, 30), hb(17), f(13, 7), 1), s2 = source7(f(29, 28), hb(16), f(6, 0), 1); for (Operand* o : {&d, &s1, &s2}) if (o->bank == Bank::I) o->n *= 4;
        V x = register_bits(s1), y = register_bits(s2), sum = b.u2(U2::And, f(18, 18) ? y : x, b.constant(0xFF000000)); const bool away = f(18, 18);
        auto byte = [&](V v, u32 c) { return b.f2(F2::Mul, b.from_int(b.u2(U2::And, b.u2(U2::Shr, v, b.constant(c * 8)), b.constant(255)), false), num(1.f / 255)); };
        for (u32 c = 0; c < 3; c++) {
            auto by = [&](V what, u32 k, bool other) { V r; switch (k) { case 0: return other ? what : num(0); case 1: r = byte(x, c); break; case 2: r = byte(y, c); break; case 3: r = byte(x, 3); break; case 4: r = byte(y, 3); break; default: unknown("a sum of bytes"); } return b.f2(F2::Mul, what, other ? b.f2(F2::Add, num(1), b.f1(F1::Neg, r)) : r); };
            V l = by(byte(x, c), h(8, 6), hb(24)), r = by(byte(y, c), h(5, 3), hb(15)), t = b.f2(F2::Add, l, away ? b.f1(F1::Neg, r) : r);
            t = b.f1(F1::Round, b.f2(F2::Mul, b.f2(F2::Min, b.f2(F2::Max, t, num(0)), num(1)), num(255))); sum = b.u2(U2::Or, sum, b.u2(U2::Shl, b.to_int(t, false), b.constant(c * 8)));
        }
        if (both) sum = b.u2(U2::Or, b.u2(U2::And, sum, b.constant(0xFFFFFF)), b.u2(U2::Shl, b.to_int(b.f1(F1::Round, b.f2(F2::Mul, b.f2(F2::Mul, byte(x, 3), byte(y, 3)), num(255))), false), b.constant(24)));
        // Stranger of Sword City's, which has alpha as the usual way of drawing over has it: what's drawn, and as much of what's there as that lets through.
        if (over) { V p = byte(x, 3), q = byte(y, 3); V t = b.f2(F2::Add, p, b.f2(F2::Mul, q, b.f2(F2::Add, num(1), b.f1(F1::Neg, p)))); sum = b.u2(U2::Or, b.u2(U2::And, sum, b.constant(0xFFFFFF)), b.u2(U2::Shl, b.to_int(b.f1(F1::Round, b.f2(F2::Mul, t, num(255))), false), b.constant(24))); }
        put(d.bank, d.n, sum);
    }

    // Odin Sphere's six: onto what's there, adding to it and taking from it, by the alpha of what's drawn or of what's there.
    // Alpha isn't certain. By what's drawn's, it's taken to build up as drawing over does: the game starts some pictures off clear, and then colours
    // only what's been drawn on them, which is what the other three are for. Those are taken to leave it as it was.
    void blend_onto() {
        const bool by_there = h(14, 9) == 5; const u32 k = f(20, 14);
        if (hb(22) || hb(18) || hb(2) || !hb(23) || !hb(24) || hb(15) || hb(21) == by_there || hb(20) != by_there || (k && k != 0x14)) unknown("a sum of bytes");
        predicate_short(); using U2 = Builder::U2; const bool away = k != 0;
        Operand d = dest7(h(1, 0), hb(19), f(27, 21), 1), s1 = source7(f(31, 30), hb(17), f(13, 7), 1), s2 = source7(f(29, 28), hb(16), f(6, 0), 1); for (Operand* o : {&d, &s1, &s2}) if (o->bank == Bank::I) o->n *= 4;
        V x = register_bits(s1), y = register_bits(s2);
        auto byte = [&](V v, u32 c) { return b.f2(F2::Mul, b.from_int(b.u2(U2::And, b.u2(U2::Shr, v, b.constant(c * 8)), b.constant(255)), false), num(1.f / 255)); };
        auto by = [&](V what, u32 c, u32 how, bool other) { V r; switch (how) { case 0: return other ? what : num(0); case 1: r = byte(x, c); break; case 2: r = byte(y, c); break; case 3: r = byte(x, 3); break; case 4: r = byte(y, 3); break; default: unknown("a sum of bytes"); } return b.f2(F2::Mul, what, other ? b.f2(F2::Add, num(1), b.f1(F1::Neg, r)) : r); };
        V sum = b.u2(U2::And, x, b.constant(0xFF000000));
        if (!by_there) { V p = byte(x, 3), q = byte(y, 3), t = b.f2(F2::Add, q, b.f2(F2::Mul, p, b.f2(F2::Add, num(1), b.f1(F1::Neg, q)))); sum = b.u2(U2::Shl, b.to_int(b.f1(F1::Round, b.f2(F2::Mul, t, num(255))), false), b.constant(24)); }
        for (u32 c = 0; c < 3; c++) {
            V l = by(byte(x, c), c, h(8, 6), true), r = by(byte(y, c), c, h(5, 3), false), t = b.f2(F2::Add, l, away ? b.f1(F1::Neg, r) : r);
            t = b.f1(F1::Round, b.f2(F2::Mul, b.f2(F2::Min, b.f2(F2::Max, t, num(0)), num(1)), num(255))); sum = b.u2(U2::Or, sum, b.u2(U2::Shl, b.to_int(t, false), b.constant(c * 8)));
        }
        put(d.bank, d.n, sum);
    }

    // ---- 0x90: four bytes of 0 to 1, each a sum of two products. The compiler moves truth values with it.
    void bytes() {
        u32 p = h(26, 25); has_pred = p != 0; if (p) { pred = b.load_pred(p == 2); if (p == 3) pred = b.logic_not(pred); }
        Operand d = dest7(h(1, 0), hb(19), f(27, 21), 1), s1 = source7(f(31, 30), hb(17), f(13, 7), 1), s2 = source7(f(29, 28), hb(16), f(6, 0), 1); for (Operand* o : {&d, &s1, &s2}) if (o->bank == Bank::I) o->n *= 4;
        using U2 = Builder::U2; V x = register_bits(s1), y = register_bits(s2); auto byte = [&](V v, u32 c) { return b.f2(F2::Mul, b.from_int(b.u2(U2::And, b.u2(U2::Shr, v, b.constant(c * 8)), b.constant(255)), false), num(1.f / 255)); };
        u32 mask = h(14, 12) | u32(hb(11)) << 3, bits = 0; V sum = b.constant(0);
        for (u32 c = 0; c < 4; c++) if (mask >> c & 1) {
            V u = byte(x, c), v = byte(y, c); u32 how = c == 3 ? h(10, 9) : h(21, 20);
            auto by = [&](V what, u32 k, bool other) { V r; switch (k) { case 0: return other ? what : num(0); case 2: r = u; break; case 3: r = byte(x, 3); break; case 6: r = v; break; case 7: r = byte(y, 3); break; default: unknown("a sum of bytes"); } return b.f2(F2::Mul, what, other ? b.f2(F2::Add, num(1), b.f1(F1::Neg, r)) : r); };
            V l = by(u, h(8, 6), hb(24)), r = by(v, h(5, 3), hb(15)), t = how < 2 ? b.f2(F2::Add, l, how ? b.f1(F1::Neg, r) : r) : b.f2(how == 2 ? F2::Min : F2::Max, l, r);
            t = b.f1(F1::Round, b.f2(F2::Mul, b.f2(F2::Min, b.f2(F2::Max, t, num(0)), num(1)), num(255))); sum = b.u2(U2::Or, sum, b.u2(U2::Shl, b.to_int(t, false), b.constant(c * 8))); bits |= 0xFFu << (c * 8);
        }
        if (bits != ~0u) sum = b.u2(U2::Or, sum, b.u2(U2::And, b.load(d.bank, d.n), b.constant(~bits)));
        put(d.bank, d.n, sum);
    }

    void decide(V yes) {
        V c; u32 to = h(3, 2);
        if (condition(c)) { V old = b.load_pred(to); yes = b.logic_not(b.logic_and(b.logic_not(b.logic_and(c, yes)), b.logic_not(b.logic_and(b.logic_not(c), old)))); }
        b.store_pred(to, yes);
    }

    // ---- 0xE0: read a texture
    void texture() {
        predicate3(h(26, 24));
        u32 format = h(15, 14), dims = h(11, 10), kind = h(9, 8), n = 1 + dims;
        if (dims == 0 || dims == 3) unknown("a texture of this shape");
        if (hb(17) || f(31, 30) != 3) unknown("a texture from elsewhere");
        const bool shared = h(6, 3) == 12, corners = shared || h(6, 3) == 4; if (!corners && h(6, 4)) unknown("a texture read of this kind");
        Operand s = source7(hb(2) ? 2 : 0, false, f(20, 14), 2), d{hb(7) ? main(Bank::PA) : Bank::R, f(27, 21)};
        auto it = samplers ? samplers->find(f(13, 7) * 2) : std::map<u32, u32>::const_iterator{};
        if (!samplers || it == samplers->end()) unknown("a texture we can't find");
        Builder::Look l{it->second, dims == 2, Builder::Look::How(kind), {}, {}}; V out[4]; bool half = !corners && hb(3);
        for (u32 c = 0; c < 3; c++) l.at[c] = c < n ? read(s, c, half) : num(0);
        if (kind) {
            Operand e = source7(f(29, 28), hb(16), f(6, 0), 2);
            if (kind < 3) l.extra[0] = read(e, 0, false);
            else for (u32 i = 0; i < 2 * n; i++) { Operand x = e; if (x.bank == Bank::I) x.n += i / n; else x.n += i / n * 2 * ((n + 1) / 2); l.extra[i] = read(x, i % n, false); } // each slope starts at an even register
        }
        if (corners) { // four registers of dots, then (unless the program works them out for itself) two of shares, which go with the dots in the opposite order
            if (dims != 1 || format != 3) unknown("a texture read of this kind");
            V shares[4]; b.corners(l, out, shares); std::reverse(shares, shares + 4); write(d, 15, out, false); if (shared) write({d.bank, d.n + 4}, 15, shares, true); return;
        }
        b.sample(l, out);
        if (format != 2 && format != 3) unknown("a texture read as bytes");
        write(d, hb(19) ? 1 : 15, out, format == 2); // marked when only one number's wanted: what's beside it is left alone
    }

    // ---- 0xF8: branches, throwing pixels away, and marks for the hardware's own use
    void control() {
        u32 hi = u32(w >> 32), kind = hi & 0xFFF00000;
        if (kind == 0xFA400000) return;                                    // the start of a part
        if (kind == 0xFA100000) { for (size_t i = 0; i < 4; i++) steps[i] = u8(w >> (i * 8)); listed = hi & 15; return; }
        if ((hi & 0xFFFBFFFF) == 0xFB100000 && !(f(31, 0) & 0xFF000FFF)) { further = f(23, 12); return; } // (the others' places, in the rest of it, haven't been seen used)
        if (w == 0xFD10000000000000ull) return;                            // where indexed registers are counted from: from the first
        if (kind == 0xFB200000) return;                                    // hand over the vertex
        if ((hi & 0xFF300000) == 0xFC200000) {                             // a number that takes most of the instruction
            Operand d = dest7(h(1, 0), hb(19), f(27, 21), 1); if (d.bank == Bank::I) d.n *= 4; if (h(11, 9)) unknown("a number, sometimes"); put(d.bank, d.n, b.constant(f(20, 0) | h(8, 4) << 21 | h(17, 12) << 26)); return; }
        if (kind == 0xF9200000) return;                                    // wait for a texture or memory
        if (kind == 0xF9300000) {
            u32 p = h(10, 9); has_pred = p != 0; if (p) { pred = b.load_pred(p == 2); if (p != 3) pred = b.logic_not(pred); }
            V c = 0; b.kill(condition(c) ? c : 0); return;
        }
        if (w == 0xFB300000F0000000ull || w == 0xFB300000F0000408ull) { b.depth(read({Bank::R, 0}, 0, false)); return; } // the pixel's depth, which is left in the first register
        if (h(22, 20) || (h(8, 6) != 1 && h(8, 6) != 5)) unknown("a control instruction");
        if (hb(8)) return;                                                 // nothing, or the end of a part
        predicate3(h(26, 24));
        i32 by = distance(w); V c; if (!condition(c)) c = always();
        if (by <= 0) { again = c; return; }
        b.store_pred(u32(at) + 4, c); skips.push_back({at + size_t(by), u32(at) + 4}); stale = true;
    }

    static i32 distance(u64 word) { return i32(u32(word) << 12) >> 12; }
    static bool is_branch(u64 word) { u32 hi = u32(word >> 32); return hi >> 27 == 0x1F && !(hi >> 20 & 7) && (hi >> 6 & 7) == 1; }
    V again = 0;

    // ---- 0xA8: whole numbers: 16 bits times 16 bits, plus 32
    static Bank plain(bool wide, bool high) { return wide ? (high ? Bank::SA : Bank::O) : high ? Bank::PA : Bank::R; }
    void whole_mad() {
        predicate_short(); using U2 = Builder::U2;
        if (!hb(7) || !hb(23) || hb(10) || h(20, 19) || h(15, 12) || h(9, 8) || h(6, 3)) unknown("whole-number arithmetic of this kind");
        auto low = [&](V v, bool high) { return b.u2(hb(11) ? U2::Asr : U2::Shr, high ? v : b.u2(U2::Shl, v, b.constant(16)), b.constant(16)); };
        Three t = three(false);
        put(t.d.bank, t.d.n, b.u2(U2::Add, b.u2(U2::Mul, low(register_bits(t.s0), hb(24)), low(register_bits(t.s1), hb(21))), register_bits(t.s2)));
    }

    void predicate_short() { u32 p = h(26, 25); has_pred = p != 0; if (p) { pred = b.load_pred(p == 2); if (p == 3) pred = b.logic_not(pred); } }
    struct Three { Operand d, s0, s1, s2; };
    Three three(bool more) {
        Three t{dest7(h(1, 0), hb(19), f(27, 21), 1), {main(more && hb(15) ? (hb(2) ? Bank::SA : Bank::O) : hb(2) ? Bank::PA : Bank::R), f(20, 14)}, source7(f(31, 30), hb(17), f(13, 7), 1), source7(f(29, 28), hb(16), f(6, 0), 1)};
        if (t.s0.bank == Bank::R && t.s0.n >= 124) t.s0 = {Bank::I, t.s0.n - 124};
        for (Operand* o : {&t.d, &t.s0, &t.s1, &t.s2}) if (o->bank == Bank::I) o->n *= 4;
        return t;
    }
    V minus(V v) { return b.u2(Builder::U2::Add, b.u2(Builder::U2::Xor, v, b.constant(~0u)), b.constant(1)); }
    // ---- 0xD0: 32 bits times 32, plus 32. It takes two goes: one with the lower half of the first number, and one with the upper.
    void mad32() {
        predicate3(h(26, 24)); using U2 = Builder::U2;
        if (h(6, 4) || h(11, 10) || hb(21) || h(14, 12)) unknown("whole-number arithmetic of this kind");
        Three t = three(true); V x = register_bits(t.s0), y = register_bits(t.s1), z = register_bits(t.s2); bool upper = hb(20);
        V r = b.u2(U2::Mul, upper ? b.u2(U2::Shr, x, b.constant(16)) : b.u2(U2::And, x, b.constant(0xFFFF)), y); if (upper) r = b.u2(U2::Shl, r, b.constant(16));
        if (hb(8)) r = minus(r);
        put(t.d.bank, t.d.n, b.u2(U2::Add, r, hb(7) ? minus(z) : z));
    }
    // ---- 0x98 and 0xA0: four sums of 8 bits, or two of 16. The bytes' one is the second times the third, plus the first.
    void mad_small(u32 bits) {
        predicate_short(); using U2 = Builder::U2; bool small = bits == 8;
        if (h(14, 12) || (small ? hb(11) || h(10, 4) || h(21, 20) || hb(24) || hb(15) : hb(10) || hb(20) || h(5, 3) || hb(24))) unknown("whole-number arithmetic of this kind");
        Three t = three(false); V x = register_bits(t.s0), y = register_bits(t.s1), z = register_bits(t.s2), sum = b.constant(0); u32 ones = (1u << bits) - 1;
        auto part = [&](const Operand& o, V v, u32 c) { return b.u2(U2::Shr, v, b.constant(o.bank == Bank::Imm ? 0 : c * bits)); };
        for (u32 c = 0; c < 32 / bits; c++) {
            V i = part(t.s0, x, c), j = part(t.s1, y, c), k = part(t.s2, z, c), r;
            if (small) r = b.u2(U2::Add, b.u2(U2::Mul, j, k), hb(3) ? minus(i) : i); else r = b.u2(U2::Add, b.u2(U2::Mul, i, j), hb(21) ? minus(k) : k);
            sum = b.u2(U2::Or, sum, b.u2(U2::Shl, b.u2(U2::And, r, b.constant(ones)), b.constant(c * bits)));
        }
        put(t.d.bank, t.d.n, sum);
    }

    // ---- 0xE8: read memory, one or more registers' worth
    // Two ways of saying where: from an address, or in the memory that each vertex or pixel has to itself. An offset is a number of
    // registers; or, in a register, bytes in the lower half and registers in the upper one.
    void memory(bool write_it) {
        predicate3(h(26, 24)); using U2 = Builder::U2; bool own = h(11, 10) == 1, moves = hb(21);
        if (!hb(23) || h(20, 19) || h(11, 10) > 1 || h(9, 8) || h(6, 3) || hb(1) || (!write_it && (!hb(16) || f(29, 28) != 2 || f(6, 0)))) unknown("memory used this way");
        if (own && !moves) unknown("memory used this way");
        if (!own && (write_it || !reads_memory)) unknown("memory that isn't a uniform buffer");
        Operand s{main(plain(hb(18), hb(2))), f(20, 14)}, o = source7(f(31, 30), hb(17), f(13, 7), 1), d{hb(7) ? main(Bank::PA) : Bank::R, f(27, 21)}, x = source7(f(29, 28), hb(16), f(6, 0), 1);
        for (Operand* q : {&o, &x}) if (q->bank == Bank::I) q->n *= 4;
        u32 n = h(15, 12) + 1; if (own && n > 1) unknown("memory used this way");
        if (own) {
            V at = o.bank == Bank::Imm ? b.constant(o.n & 15) : b.u2(U2::And, b.u2(U2::Shr, register_bits(o), b.constant(2)), b.constant(0x3FFF));
            if (!write_it) { V v = b.own(at); return put(d.bank, d.n, v); }
            V v = register_bits(x), c; b.own(at, condition(c) ? b.select(c, v, b.own(at)) : v); return;
        }
        V from = register_bits(s), got[16];
        // The address is moved on before each read, which is why the hardware's given one that's 4 too low.
        if (o.bank != Bank::Imm) { V r = register_bits(o); from = b.u2(U2::Add, from, b.u2(U2::Add, b.u2(U2::And, r, b.constant(0xFFFF)), b.u2(U2::Shl, b.u2(U2::Shr, r, b.constant(16)), b.constant(2)))); }
        else from = b.u2(U2::Add, from, b.constant((o.n + 1) * 4));
        for (u32 i = 0; i < n; i++) got[i] = b.memory(b.u2(U2::Add, from, b.constant(i * 4)));
        for (u32 i = 0; i < n; i++) put(d.bank, d.n + i, got[i]);
    }

    void one(u64 word) { carry_out(word); }
    void carry_out(u64 word) {
        w = word; has_pred = false; settle();
        u32 op = h(31, 27); if (further && op != 0x07 && op != 0x0F && op != 0x1F) unknown("registers further along than they say, here,");
        switch (op) {
        case 0x00: return mad2();
        case 0x01: return arithmetic(false);
        case 0x02: return arithmetic(true);
        case 0x03: return vector();
        case 0x04: case 0x05: return pair();
        case 0x06: return function();
        case 0x07: return move();
        case 0x08: return pack();
        case 0x09: return test();
        case 0x0A: case 0x0B: case 0x0C: case 0x0D: return bitwise(op);
        case 0x0F: return test_mask();
        case 0x10: return blend();
        case 0x12: return bytes();
        case 0x13: return mad_small(8);
        case 0x14: return mad_small(16);
        case 0x15: return whole_mad();
        case 0x1A: return mad32();
        case 0x1C: return texture();
        case 0x1D: return memory(false);
        case 0x1E: return memory(true);
        case 0x1F: return control();
        default: unknown(fmt("group %02x", op << 3).c_str());
        }
    }
};

void translate(const gxp::Program& p, bool secondary, Builder& b) {
    Translator t{b, secondary}; t.samplers = &p.samplers; t.reads_memory = !p.blocks.empty(); const auto& code = secondary ? p.secondary : p.primary;
    // The loops, in order of where they start, outer ones first. Each has to be wholly inside the one round it, so any that
    // overlap are made into one. In such a loop, going back to anywhere but its start is going round again with all before
    // that place skipped; and going back from anywhere but its end, skipping the rest of this round.
    struct Loop { size_t from, to; std::vector<size_t> ends; }; std::vector<Loop> loops; u32 flags = 0x10000;
    for (size_t i = 0; i < code.size(); i++) if (Translator::is_branch(code[i])) if (i32 by = Translator::distance(code[i]); by <= 0) {
        if (size_t(-by) > i) throw Error("a shader that jumps out of itself");
        loops.push_back({i - size_t(-by), i, {i}}); }
    for (bool again = true; again;) { // two that overlap become one
        again = false;
        for (size_t i = 0; i < loops.size() && !again; i++) for (size_t k = 0; k < loops.size() && !again; k++) if (Loop &x = loops[i], &y = loops[k]; x.from < y.from && y.from <= x.to && y.to > x.to) { x.to = y.to; x.ends.insert(x.ends.end(), y.ends.begin(), y.ends.end()); loops.erase(loops.begin() + std::ptrdiff_t(k)); again = true; }
    }
    std::stable_sort(loops.begin(), loops.end(), [](auto& x, auto& y) { return x.from != y.from ? x.from < y.from : x.to > y.to; });
    struct Open { Loop loop; size_t next; std::vector<Translator::Skip> skips; std::array<u8, 4> steps; u32 listed; u32 flag; std::vector<size_t> starts; }; std::vector<Open> open; size_t next = 0;
    // For one that's been made of several: a flag for each place to start from, and one for having finished this round early.
    auto round = [&](Open& o) {
        if (o.starts.empty()) return;
        b.store_pred(o.flag, t.never()); t.skips.push_back({o.loop.to + 1, o.flag});
        for (size_t i = 0; i < o.starts.size(); i++) if (o.starts[i] != o.loop.from) { u32 k = o.flag + 1 + u32(i) * 2; b.store_pred(k + 1, b.load_pred(k)); t.skips.push_back({o.starts[i], k + 1}); }
        for (size_t i = 0; i < o.starts.size(); i++) b.store_pred(o.flag + 1 + u32(i) * 2, t.never());
        t.stale = true;
    };
    while (t.at < code.size()) {
        for (; next < loops.size() && loops[next].from == t.at; t.stale = true) {
            Open o{loops[next], next + 1, t.skips, t.steps, t.listed, flags, {}};
            if (o.loop.ends.size() > 1) for (size_t e : o.loop.ends) { size_t to = e - size_t(-Translator::distance(code[e])); if (std::find(o.starts.begin(), o.starts.end(), to) == o.starts.end()) o.starts.push_back(to); }
            flags += 1 + u32(o.starts.size()) * 2; for (size_t i = 0; i < o.starts.size(); i++) b.store_pred(o.flag + 1 + u32(i) * 2, t.never());
            b.loop_begin(); open.push_back(o); next++; round(open.back());
        }
        t.again = 0; t.one(code[t.at]); V again = t.again;
        if (!open.empty() && !open.back().starts.empty()) {
            Open& o = open.back();
            if (again && std::find(o.loop.ends.begin(), o.loop.ends.end(), t.at) != o.loop.ends.end()) {
                size_t to = t.at - size_t(-Translator::distance(code[t.at])), i = size_t(std::find(o.starts.begin(), o.starts.end(), to) - o.starts.begin()); u32 k = o.flag + 1 + u32(i) * 2;
                b.store_pred(k, t.either_of(b.load_pred(k), again)); b.store_pred(o.flag, t.either_of(b.load_pred(o.flag), again)); t.stale = true;
            }
            if (o.loop.to == t.at) { again = t.never(); for (size_t i = 0; i < o.starts.size(); i++) again = t.either_of(again, b.load_pred(o.flag + 1 + u32(i) * 2)); }
        }
        if (!open.empty() && open.back().loop.to == t.at) {
            t.stale = true;
            if (b.loop_end(again)) { Open& o = open.back(); t.at = o.loop.from; next = o.next; t.skips = o.skips; t.steps = o.steps; t.listed = o.listed; round(o); continue; }
            open.pop_back();
        }
        t.at++;
    }
}
}
