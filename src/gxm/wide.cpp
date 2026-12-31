// SPDX-License-Identifier: GPL-3.0-or-later
// Pixels that say more than 8 bits a colour can: floats, 16 bits, and signed numbers.
#include "formats.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace gxm {
float from_half(u16 h) {
    u32 s = u32(h & 0x8000) << 16, e = h >> 10 & 31, m = h & 1023, b; float f;
    if (e == 0) { f = float(m) * (1.f / 16777216); return s ? -f : f; }
    b = s | (e == 31 ? 0x7F800000 : (e + 112) << 23) | m << 13; std::memcpy(&f, &b, 4); return f;
}
u16 to_half(float f) { // to the nearest; to the even one of two as near
    u32 b; std::memcpy(&b, &f, 4); u32 s = b >> 16 & 0x8000; b &= 0x7FFFFFFF;
    if (b > 0x7F800000) return u16(s | 0x7E00);
    if (b >= 0x477FF000) return u16(s | 0x7C00);
    if (b < 0x38800000) { std::memcpy(&f, &b, 4); return u16(s | u32(std::nearbyint(f * 16777216.f))); }
    u32 r = b - 0x38000000, h = r >> 13, rest = r & 0x1FFF; return u16(s | (h + (rest > 0x1000 || (rest == 0x1000 && (h & 1)))));
}
// Floats with no sign, and 5 or 6 bits after the exponent
static float small(u32 v, u32 bits) { return from_half(u16((v & ((32u << bits) - 1)) << (10 - bits))); }
static u32 to_small(float f, u32 bits) { u32 h = to_half(f), k = 10 - bits; if (h & 0x8000 || h > 0x7C00) return 0; return std::min<u32>(h == 0x7C00 ? h >> k : (h + (1u << (k - 1))) >> k, h == 0x7C00 ? 31u << bits : (31u << bits) - 1); }
static float unorm(u32 v, u32 most) { return float(double(v) / most); }
static float snorm(i32 v, i32 most) { return std::max(-1.f, float(v) / float(most)); }
static u32 to_unorm(float f, u32 most) { return f > 0 ? u32(std::min(1.0, double(f)) * most + .5) : 0; } // (not a number: 0)
static i32 to_snorm(float f, i32 most) { return std::isnan(f) ? 0 : i32(std::lround(std::clamp(f, -1.f, 1.f) * float(most))); }

u32 detail(u32 b) {
    switch (b) {
    case S8: case S88: case S8888: case F16: case F1616: case F16X4: case U2101010: case SE5M9: case F111110: case U2F10: return 1;
    case S16: case U1616: case S1616: case U16X4: case S16X4: case F3232: return 2;
    case U16: case F32: case F32M: case X8U24: return 3; // one float, as distances are
    default: return 0;
    }
}
// The parts of a pixel, lowest in memory first. `small_first`: the small one of an uneven set comes first. Returns how many there are.
static u32 parts(u32 b, bool small_first, const u8* p, float (&c)[4]) {
    u32 w = 0; if (bits_per_pixel(b) >= 32) std::memcpy(&w, p, 4);
    auto h = [&](u32 i) { u16 v; std::memcpy(&v, p + i * 2, 2); return v; };
    auto each = [&](u32 n, auto f) { for (u32 i = 0; i < n; i++) c[i] = f(i); return n; };
    switch (b) {
    case U8: return each(1, [&](u32 i) { return unorm(p[i], 255); }); case U88: return each(2, [&](u32 i) { return unorm(p[i], 255); });
    case S8: return each(1, [&](u32 i) { return snorm(i8(p[i]), 127); }); case S88: return each(2, [&](u32 i) { return snorm(i8(p[i]), 127); }); case S8888: return each(4, [&](u32 i) { return snorm(i8(p[i]), 127); });
    case F16: return each(1, [&](u32 i) { return from_half(h(i)); }); case F1616: return each(2, [&](u32 i) { return from_half(h(i)); }); case F16X4: return each(4, [&](u32 i) { return from_half(h(i)); });
    case U16: return each(1, [&](u32 i) { return unorm(h(i), 65535); }); case U1616: return each(2, [&](u32 i) { return unorm(h(i), 65535); }); case U16X4: return each(4, [&](u32 i) { return unorm(h(i), 65535); });
    case S16: return each(1, [&](u32 i) { return snorm(i16(h(i)), 32767); }); case S1616: return each(2, [&](u32 i) { return snorm(i16(h(i)), 32767); }); case S16X4: return each(4, [&](u32 i) { return snorm(i16(h(i)), 32767); });
    case F32: std::memcpy(c, p, 4); return 1; case F3232: std::memcpy(c, p, 8); return 2;
    case F32M: w &= 0x7FFFFFFF; std::memcpy(c, &w, 4); return 1; // (the top bit is a mask)
    case X8U24: c[0] = unorm(w & 0xFFFFFF, 0xFFFFFF); return 1;
    case U2101010: case U2F10: { u32 low = small_first ? 1 : 0; for (u32 i = 0; i < 3; i++) { u32 v = w >> (i * 10 + low * 2) & 1023; c[i + low] = b == U2F10 ? small(v, 5) : unorm(v, 1023); } c[low ? 0 : 3] = unorm(low ? w & 3 : w >> 30, 3); return 4; }
    case F111110: if (small_first) { c[0] = small(w, 5); c[1] = small(w >> 10, 6); c[2] = small(w >> 21, 6); } else { c[0] = small(w, 6); c[1] = small(w >> 11, 6); c[2] = small(w >> 22, 5); } return 3;
    case SE5M9: for (u32 i = 0; i < 3; i++) c[i] = std::ldexp(float(w >> (i * 9) & 511), int(w >> 27) - 24); return 3;
    default: return 0;
    }
}
static void put_parts(u32 b, bool small_first, const float (&c)[4], u8* p) {
    auto h = [&](u32 n, auto f) { for (u32 i = 0; i < n; i++) { u16 v = u16(f(c[i])); std::memcpy(p + i * 2, &v, 2); } };
    auto word = [&](u32 w) { std::memcpy(p, &w, 4); };
    switch (b) {
    case U8: case U88: for (u32 i = 0; i < (b == U8 ? 1u : 2u); i++) p[i] = u8(to_unorm(c[i], 255)); return;
    case S8: case S88: case S8888: for (u32 i = 0; i < (b == S8 ? 1u : b == S88 ? 2u : 4u); i++) p[i] = u8(to_snorm(c[i], 127)); return;
    case F16: return h(1, to_half); case F1616: return h(2, to_half); case F16X4: return h(4, to_half);
    case U16: case U1616: return h(b == U16 ? 1 : 2, [](float f) { return to_unorm(f, 65535); });
    case S16: case S1616: return h(b == S16 ? 1 : 2, [](float f) { return to_snorm(f, 32767); });
    case F32: std::memcpy(p, c, 4); return; case F3232: std::memcpy(p, c, 8); return;
    case U2101010: case U2F10: { u32 low = small_first ? 1 : 0, w = to_unorm(c[low ? 0 : 3], 3) << (low ? 0 : 30); for (u32 i = 0; i < 3; i++) w |= (b == U2F10 ? to_small(c[i + low], 5) : to_unorm(c[i + low], 1023)) << (i * 10 + low * 2); return word(w); }
    case F111110: return word(small_first ? to_small(c[0], 5) | to_small(c[1], 6) << 10 | to_small(c[2], 6) << 21 : to_small(c[0], 6) | to_small(c[1], 6) << 11 | to_small(c[2], 5) << 22);
    case SE5M9: { // one exponent for all three
        float v[3], most = 0; for (u32 i = 0; i < 3; i++) most = std::max(most, v[i] = c[i] > 0 ? std::min(c[i], 65408.f) : 0.f);
        int e; std::frexp(most, &e); e = std::max(e, -15); if (std::lround(std::ldexp(most, 9 - e)) == 512) e++;
        u32 w = u32(e + 15) << 27; for (u32 i = 0; i < 3; i++) w |= u32(std::lround(std::ldexp(v[i], 9 - e))) << (i * 9); return word(w); }
    }
}
// Where each of red, green, blue and alpha comes from: one of the parts, 0 or 1
static const char* order(u32 n, u32 sw) {
    static const char *const four[8] = {"abcd", "cbad", "dcba", "bcda", "abc1", "cba1", "dcb1", "bcd1"}, *const three[2] = {"abc1", "cba1"},
        *const two[8] = {"ab01", "ab00", "aaab", "bbba", "abab", "ba00", "ba00", "ba00"}, *const one[8] = {"a001", "a000", "a111", "aaaa", "aaa0", "aaa1", "000a", "111a"};
    return n == 4 ? four[sw & 7] : n == 3 ? three[sw & 1] : n == 2 ? two[sw & 7] : one[sw & 7];
}
const char* one_order(u32 sw) { return order(1, sw); }
static void give(const float (&v)[4], u32 much, u8* out) { if (much == 2) std::memcpy(out, v, 16); else for (u32 i = 0; i < 4; i++) { u16 h = to_half(v[i]); std::memcpy(out + i * 2, &h, 2); } }
void wide_texel(u32 b, u32 sw, const u8* p, u32 much, u8* out) {
    if (b == F16X4 && !sw && much == 1) { std::memcpy(out, p, 8); return; }
    float c[4], v[4]; const char* o = order(parts(b, (sw & 3) >= 2 || (b == F111110 && sw & 1), p, c), sw);
    for (u32 i = 0; i < 4; i++) v[i] = o[i] >= 'a' ? c[o[i] - 'a'] : float(o[i] - '0');
    give(v, much, out);
}

// ---- Drawing surfaces
struct Place { u32 base; u8 n; }; // the texture format with the same layout, and how many parts it has
static Place place(u32 f) {
    switch (f & 0xF1800000) {
    case 0xF0000000: return {F16, 1}; case 0x00800000: return {F1616, 2}; case 0x10800000: return {F32, 1}; case 0x20800000: return {S16, 1}; case 0x30800000: return {S1616, 2}; case 0x40800000: return {U16, 1}; case 0x50800000: return {U1616, 2};
    case 0x60800000: return {U2101010, 4}; case 0x90800000: return {S8, 1}; case 0xB0800000: return {U88, 2}; case 0xC0800000: return {S88, 2}; case 0xE0800000: return {S8888, 4};
    case 0x01000000: return {F16X4, 4}; case 0x11000000: return {F3232, 2}; case 0x21000000: return {F111110, 3}; case 0x31000000: return {SE5M9, 3}; case 0x41000000: return {U2F10, 4};
    default: return {0, 0};
    }
}
u32 wide_surface_bytes(u32 f) { auto p = place(f); return p.n ? bits_per_pixel(p.base) / 8 : 0; }
static const char* surface_order(Place p, u32 sw) { // which colour goes in each part
    static const char *const four[4] = {"0123", "2103", "3210", "3012"}, *const two[4] = {"01", "10", "30", "03"};
    return p.n == 4 ? four[sw] : p.n == 3 ? (sw & 1 ? "210" : "012") : p.n == 2 ? two[sw] : sw & 1 ? (p.base == S8 ? "3" : "1") : "0";
}
bool read_as_drawn(u32 f, u32 base, u32 sw, char (&o)[4]) {
    Place k = place(f); if ((f & 0xF1800000) == 0) k = {U8888, 4}; else if ((f & 0xF1800000) == 0x80800000) k = {U8, 1};
    const u32 fs = f >> 20 & 3; if (!k.n || k.base != base) return false;
    const bool uneven = base == U2F10 || base == U2101010 || base == F111110, first = k.n == 4 ? fs >= 2 : fs & 1, then = k.n == 4 ? (sw & 3) >= 2 : sw & 1; if (uneven && first != then) return false;
    const char *in = surface_order(k, fs), *out = order(k.n, sw); for (u32 i = 0; i < 4; i++) o[i] = out[i] >= 'a' ? in[out[i] - 'a'] : out[i] == '0' ? 'z' : 'o';
    return true;
}
u32 surface_detail(u32 f) { auto p = place(f); return !p.n ? 0 : p.base == U88 ? 1 : std::min(detail(p.base), 2u); }
void wide_load(u32 f, const u8* p, u32 much, u8* out) {
    if (f == 0x01000000 && much == 1) { std::memcpy(out, p, 8); return; }
    Place k = place(f); u32 sw = f >> 20 & 3; const char* o = surface_order(k, sw); float c[4], v[4] = {0, 0, 0, 1};
    parts(k.base, k.n == 4 ? sw >= 2 : k.base == F111110 && sw & 1, p, c); for (u32 i = 0; i < k.n; i++) v[o[i] - '0'] = c[i];
    give(v, much, out);
}
void wide_store(u32 f, const u8* in, u32 much, u8* p) {
    if (f == 0x01000000 && much == 1) { std::memcpy(p, in, 8); return; }
    Place k = place(f); u32 sw = f >> 20 & 3; const char* o = surface_order(k, sw); float c[4]{}, v[4];
    if (much == 2) std::memcpy(v, in, 16); else for (u32 i = 0; i < 4; i++) { u16 h; std::memcpy(&h, in + i * 2, 2); v[i] = from_half(h); }
    for (u32 i = 0; i < k.n; i++) c[i] = v[o[i] - '0'];
    put_parts(k.base, k.n == 4 ? sw >= 2 : k.base == F111110 && sw & 1, c, p);
}
}
