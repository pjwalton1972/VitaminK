// SPDX-License-Identifier: GPL-3.0-or-later
// The encodings are from the Vita Development Wiki's SGX543 page (CC BY), filled in where it leaves gaps
// by studying public shaders beside their source. tests/shaders checks the results.
#include "usse.h"
#include <array>

namespace usse {
#include "constants.inc"

struct Operand { Bank bank = Bank::R; u32 n = 0; }; // n in single registers, or in whole ones for I and Const
using F1 = Builder::F1; using F2 = Builder::F2; using Cmp = Builder::Cmp;
using Swizzle = std::array<u8, 4>;                  // 0-3 x y z w, 4 zero, 5 one, 6 two, 7 a half

// Swizzles written as they're usually read.
static constexpr Swizzle S(const char* s) {
    Swizzle r{};
    for (int i = 0; i < 4; i++) { char c = s[i]; r[size_t(i)] = c == 'x' ? 0 : c == 'y' ? 1 : c == 'z' ? 2 : c == 'w' ? 3 : c == '0' ? 4 : c == '1' ? 5 : c == '2' ? 6 : 7; }
    return r;
}
static const Swizzle VEC4[16] = {S("xxxx"), S("yyyy"), S("zzzz"), S("wwww"), S("xyzw"), S("yzww"), S("xyzz"), S("xxyz"), S("xyxy"), S("xywz"), S("zxyw"), S("zwzw"), S("yzxz"), S("xxyy"), S("xzww"), S("xyz1")};
static const Swizzle VEC3[32] = {
    S("xxxx"), S("yyyx"), S("zzzx"), S("wwwx"), S("xyzx"), S("yzwx"), S("xxyx"), S("xyxx"), S("yyxx"), S("yyzx"), S("zxyx"), S("xzyx"), S("yzxx"), S("zyxx"), S("zzyx"), S("xy1x"),
    S("xyyx"), S("yxyx"), S("xxzx"), S("yxxx"), S("xy0x"), S("x10x"), S("000x"), S("111x"), S("hhhx"), S("222x"), S("x00x"), S("hhhh"), S("hhhh"), S("hhhh"), S("hhhh"), S("hhhh")};

struct Translator {
    Builder& b; bool secondary; u64 w = 0; V pred = 0; bool has_pred = false;
    // How a repeated instruction steps through registers: for the destination and three sources, either an
    // amount to add each time, or (where `listed`) four 2-bit offsets, one for each time round.
    u8 steps[4] = {1, 1, 1, 1}; u32 listed = 0;
    Operand advance(Operand o, u32 slot, u32 i, u32 unit = 2) const {
        if (o.bank == Bank::Const || o.bank == Bank::Imm) return o;
        i32 k = listed >> slot & 1 ? steps[slot] >> (i * 2) & 3 : i32(i) * i8(steps[slot]);
        o.n = u32(i32(o.n) + k * i32(o.bank == Bank::I ? 1 : unit)); return o;
    }

    u32 f(int hi, int lo) const { return u32(w >> lo) & ((1u << (hi - lo + 1)) - 1); }   // bits of the low word
    u32 h(int hi, int lo) const { return f(hi + 32, lo + 32); }                           // and the high one
    bool hb(int n) const { return h(n, n); }
    [[noreturn]] void unknown(const char* what) const { throw Error(fmt("shader instruction %08x %08x: %s isn't handled yet", u32(w >> 32), u32(w), what)); }

    // While the secondary program runs, "primary" registers are the ones the main program knows as secondary.
    Bank main(Bank k) const { return secondary && k == Bank::PA ? Bank::SA : k; }
    // Registers in pairs, 6-bit numbers; the last four are the internal ones, unless `internal` says otherwise.
    Operand source(u32 bank, bool alt, u32 n) const {
        if (alt) { if (bank == 1) return {Bank::Const, n}; if (bank == 2) return {Bank::Imm, n}; unknown("an indexed operand"); }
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
        if (alt) { if (bank == 1) return {Bank::Const, n & 63}; if (bank == 2) return {Bank::Imm, n}; unknown("an indexed operand"); }
        if (bank == 0 && n >= 124) return {Bank::I, n - 124};
        return {main(Bank(bank)), n * unit};
    }
    Operand dest7(u32 bank, bool alt, u32 n, u32 unit) const {
        if (alt) { if (bank == 0) return {Bank::SA, n * unit}; unknown("an indexed destination"); }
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
        default: return half ? b.half(b.load(o.bank, o.n + c / 2), c & 1) : b.as_float(b.load(o.bank, o.n + c));
        }
    }
    V source_mod(V v, bool abs, bool neg) { if (abs) v = b.f1(F1::Abs, v); return neg ? b.f1(F1::Neg, v) : v; }
    V keep(V fresh, V old) { return has_pred ? b.select(pred, fresh, old) : fresh; }
    void put(Bank bank, u32 n, V bits) { b.store(bank, n, has_pred ? b.select(pred, bits, b.load(bank, n)) : bits); }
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
            case 2: r[c] = b.f1(F1::Fract, a(c)); break;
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
        if (h(13, 12)) unknown("a repeated vector instruction");
        Operand d = dest(h(1, 0), hb(19), f(27, 22)), s1 = source(f(31, 30), hb(17), f(5, 0)), s2{Bank::I, f(29, 28)};
        u32 mask = h(10, 7); bool four = hb(20); V r[4]{};
        if (hb(21)) {
            Operand s3{Bank::I, f(13, 12)};
            u32 k1 = f(10, 6), k2 = u32(hb(2)) << 4 | f(21, 18), k3 = u32(hb(22)) << 4 | f(17, 14);
            auto table = [&](u32 k) { if (!four) return VEC3[k]; if (k > 15) unknown("a four-channel swizzle"); return VEC4[k]; };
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
        u32 kind = h(15, 14), type = h(10, 8), reps = h(13, 12) + 1;
        if (kind == 3 || kind == 2) unknown("a byte-wise conditional move");
        bool half = type == 4, whole = type == 5 || type == 2; // f16; f32 and i32 move whole registers
        if (!half && !whole) unknown("a move of this type");
        Operand d = dest(h(1, 0), hb(19), f(23, 18)), s = source(f(31, 30), hb(17), f(11, 6)), s0{}, s2{};
        Swizzle z = VEC4[h(6, 3)]; u32 mask = f(27, 24);
        if (kind) { s0 = source(hb(2) ? 2 : 0, false, f(17, 12)); s2 = source(f(29, 28), hb(16), f(5, 0)); }
        u32 test = hb(22) << 1 | u32(hb(7));
        for (u32 i = 0; i < reps; i++) {
            Operand di = advance(d, 0, i), si = advance(s, kind ? 2 : 1, i); V r[4]{};
            // 16-bit values move in pairs, except in the internal registers.
            u32 m = di.bank == Bank::I ? mask : half ? (mask & 1 ? 3u : 0) | (mask & 4 ? 12u : 0) : mask & 3;
            for (u32 c = 0; c < 4; c++) if (m >> c & 1) {
                r[c] = read(si, z[c], half);
                if (kind) {
                    V t = read(advance(s0, 1, i), c, half), zero = num(0);
                    V yes = b.compare(test == 0 ? Cmp::Eq : test == 1 ? Cmp::Lt : test == 2 ? Cmp::Ne : Cmp::Ge, t, zero);
                    r[c] = b.select(yes, r[c], read(advance(s2, 3, i), z[c], half));
                }
            }
            write(di, m, r, half);
        }
    }

    // ---- 0x40: convert between number formats
    void pack() {
        predicate3(h(26, 24));
        u32 from = h(11, 9), to = h(8, 6), mask = h(5, 2);
        enum { U8, S8, O8, U16, S16, F16, F32, C10 };
        if (h(14, 12)) unknown("a repeated conversion");
        if (from == O8 || to == O8 || from == C10 || to == C10) unknown("a conversion of this type");
        bool scale = f(18, 18);                              // whole numbers stand for 0 to 1, or -1 to 1
        Operand d = dest7(h(1, 0), hb(19), f(27, 21), 1), s1 = source(f(31, 30), hb(17), f(13, 8)), s2 = source(f(29, 28), hb(16), f(6, 1));
        u32 pick[4] = {f(7, 7) << 1 | f(0, 0), f(17, 16), f(15, 14), f(20, 19)};
        auto limit = [](u32 t) { return t == U8 ? 255.f : t == S8 ? 127.f : t == U16 ? 65535.f : 32767.f; };
        auto wide = [](u32 t) { return t == U16 || t == S16; };
        auto neg = [](u32 t) { return t == S8 || t == S16; };
        V r[4]{};
        for (u32 c = 0; c < 4; c++) if (mask >> c & 1) {
            u32 k = pick[c];
            if (from == F32) { const Operand& s = k < 2 || s1.bank == Bank::I ? s1 : s2; r[c] = read(s, s.bank == Bank::I ? k : k & 1, false); continue; }
            if (from == F16) { r[c] = read(s1, k, true); continue; }
            if (s1.bank == Bank::I || s1.bank == Bank::Const) unknown("whole numbers from an internal register");
            u32 bits = wide(from) ? 16 : 8, per = 32 / bits; V raw = b.load(s1.bank, s1.n + k / per);
            raw = b.u2(Builder::U2::Shl, raw, b.constant(32 - bits - k % per * bits));
            raw = b.u2(neg(from) ? Builder::U2::Asr : Builder::U2::Shr, raw, b.constant(32 - bits));
            r[c] = b.from_int(raw, neg(from));
            if (scale) r[c] = b.f2(F2::Mul, r[c], num(1.f / limit(from)));
        }
        if (to == F32 || to == F16) return write(d, mask, r, to == F16);
        if (d.bank == Bank::I) unknown("whole numbers to an internal register");
        u32 bits = wide(to) ? 16 : 8, per = 32 / bits;
        for (u32 reg = 0; reg * per < 4; reg++) {
            u32 m = 0; V sum = b.constant(0);
            for (u32 c = reg * per; c < std::min(4u, (reg + 1) * per); c++) if (mask >> c & 1) {
                float top = limit(to); V x = scale ? b.f2(F2::Mul, r[c], num(top)) : r[c];
                x = b.f2(F2::Min, b.f2(F2::Max, x, num(neg(to) ? (scale ? -top : -top - 1) : 0)), num(top));
                if (scale) x = b.f1(F1::Round, x);
                u32 ones = bits == 32 ? ~0u : (1u << bits) - 1, sh = c % per * bits;
                sum = b.u2(Builder::U2::Or, sum, b.u2(Builder::U2::Shl, b.u2(Builder::U2::And, b.to_int(x, neg(to)), b.constant(ones)), b.constant(sh)));
                m |= ones << sh;
            }
            if (!m) continue;
            if (m != ~0u) sum = b.u2(Builder::U2::Or, sum, b.u2(Builder::U2::And, b.load(d.bank, d.n + reg), b.constant(~m)));
            put(d.bank, d.n + reg, sum);
        }
    }

    // ---- 0x50: bitwise. So far only as the compiler uses it to move one register: combined with an immediate 0.
    void bitwise() {
        predicate3(h(26, 24));
        if (!hb(16) || f(29, 28) != 2 || f(6, 0)) unknown("a bitwise instruction");
        Operand d = dest7(h(1, 0), hb(19), f(27, 21), 1), s = source7(f(31, 30), hb(17), f(13, 7), 1);
        if (d.bank == Bank::I || s.bank == Bank::I || s.bank == Bank::Const || s.bank == Bank::Imm) unknown("a bitwise instruction");
        put(d.bank, d.n, b.load(s.bank, s.n));
    }

    void one(u64 word) {
        w = word; has_pred = false;
        switch (u32 op = h(31, 27)) {
        case 0x00: return mad2();
        case 0x01: return arithmetic(false);
        case 0x02: return arithmetic(true);
        case 0x03: return vector();
        case 0x06: return function();
        case 0x07: return move();
        case 0x08: return pack();
        case 0x0A: return bitwise();
        case 0x1F: {
            u32 hi = u32(w >> 32);
            if ((hi & 0xFFFFF0FF) == 0xF8000040 || hi == 0xF8040140) return;   // nothing, or the end of a part
            if ((hi & 0xFFF00000) == 0xFA400000) return;                       // the start of a part
            if ((hi & 0xFFF00000) == 0xFA100000) { for (int i = 0; i < 4; i++) steps[i] = u8(w >> (i * 8)); listed = hi & 15; return; }
            if ((hi & 0xFFF00000) == 0xFB200000) return;                       // hand over the vertex
            unknown("a control instruction"); }
        default: unknown(fmt("group %02x", op << 3).c_str());
        }
    }
};

void translate(const std::vector<u64>& code, bool secondary, Builder& b) {
    Translator t{b, secondary};
    for (u64 w : code) t.one(w);
}
}
