// SPDX-License-Identifier: GPL-3.0-or-later
#include "formats.h"
#include <algorithm>
#include <cmath>

namespace gxm {
u32 bits_per_pixel(u32 b) {
    switch (b) {
    case U8: case S8: case P8: case UBC2: case UBC3: case UBC5: case SBC5: return 8;
    case UBC1: case UBC4: case SBC4: case P4: case PVRT4: case PVRTII4: return 4;
    case PVRT2: case PVRTII2: return 2;
    case U4444: case U8332: case U1555: case U565: case S556: case U88: case S88: case U16: case S16: case F16: return 16;
    case U888: case S888: return 24;
    case U8888: case S8888: case U2101010: case U1616: case S1616: case F1616: case F32: case F32M: case U2F10: case SE5M9: case F111110: case X8U24: return 32;
    case F16X4: case U16X4: case S16X4: case F3232: return 64;
    case YUV420P2: case YUV420P3: return 12;
    default: return 0;
    }
}
static bool blocks(u32 b) { return b >= PVRT2 && b <= SBC5; }
static u32 block_width(u32 b) { return b == PVRT2 || b == PVRTII2 ? 8 : 4; } // (they're all 4 high)
static u32 pow2(u32 v) { u32 p = 1; while (p < v) p <<= 1; return p; }
// As a real Vita has them (tests/graphics). Swizzled textures that aren't powers of two across are kept as if they were, and each level is half of that.
static u32 row_pixels(const Texture& t, u32 w, u32 n) {
    switch (t.type()) { case Texture::Linear: return (w + 7) & ~7u; case Texture::Tiled: return (w + 31) & ~31u; case Texture::Swizzled: case Texture::Cube: return w; case Texture::LinearStrided: return w; default: return std::max(1u, pow2(t.width()) >> n); }
}
static u32 column_pixels(const Texture& t, u32 h, u32 n) {
    switch (t.type()) { case Texture::Tiled: return (h + 31) & ~31u; case Texture::SwizzledArbitrary: case Texture::CubeArbitrary: return std::max(1u, pow2(t.height()) >> n); default: return h; }
}
std::vector<Level> levels(const Texture& t) {
    u32 b = bits_per_pixel(t.base()), W = t.width(), H = t.height(), at = 0; std::vector<Level> r; if (!b) return r;
    for (u32 n = 0; n < t.mips() && (!n || W >> n || H >> n); n++) {
        u32 w = std::max(1u, W >> n), h = std::max(1u, H >> n), row = row_pixels(t, w, n), rows = column_pixels(t, h, n);
        u32 bytes = t.type() == Texture::LinearStrided ? t.stride() * h : blocks(t.base()) ? (row + block_width(t.base()) - 1) / block_width(t.base()) * ((rows + 3) / 4) * (b * block_width(t.base()) / 2) : u32((u64(row) * rows * b + 7) / 8);
        r.push_back({w, h, at, bytes});
        at += t.type() == Texture::Linear && !blocks(t.base()) ? u32((u64(pow2(W) >> n ? pow2(W) >> n : 1) * std::max(1u, pow2(H) >> n) * b + 7) / 8) : bytes; // (room for a power of two, though its rows are only as long as they need)
    }
    return r;
}
// From one face of a cube to the next. Small ones have no gaps between them.
u32 face_bytes(const std::vector<Level>& l) { if (l.empty()) return 0; u32 n = l.back().at + l.back().bytes; const bool fine = l[0].bytes > l[0].width * l[0].height; return l.size() > 1 && l[0].width > (fine ? 8u : 16u) ? (n + 2047) & ~2047u : n; }
u64 hash(const u8* p, size_t n) {
    u64 a = 0x9E3779B97F4A7C15ull ^ n, b = a * 3, c = a * 5, d = a * 7; const u64 M = 0xFF51AFD7ED558CCDull; size_t i = 0;
    auto w = [&](size_t o) { u64 v; std::memcpy(&v, p + o, 8); return v; };
    for (; i + 32 <= n; i += 32) { a = (a ^ w(i)) * M; b = (b ^ w(i + 8)) * M; c = (c ^ w(i + 16)) * M; d = (d ^ w(i + 24)) * M; a ^= a >> 29; b ^= b >> 31; c ^= c >> 30; d ^= d >> 33; }
    for (; i < n; i++) a = (a ^ p[i]) * M;
    a ^= (b << 13 | b >> 51) * M; a ^= (c << 27 | c >> 37) * M; a ^= (d << 41 | d >> 23) * M; return a ^ a >> 32;
}

// Swizzled order: the bits of y and x take turns, y lowest; whatever's left over of the longer side goes on top.
static std::pair<std::vector<u32>, std::vector<u32>> morton(u32 w, u32 h) {
    std::vector<u32> xs(w), ys(h); u32 lw = 0, lh = 0; while (1u << lw < w) lw++; while (1u << lh < h) lh++;
    auto spread = [&](u32 v, bool x) { u32 r = 0, out = 0; for (u32 b = 0; b < std::max(lw, lh); b++) { if (b < lh) { if (!x) r |= (v >> b & 1) << out; out++; } if (b < lw) { if (x) r |= (v >> b & 1) << out; out++; } } return r; };
    for (u32 i = 0; i < w; i++) xs[i] = spread(i, true);
    for (u32 i = 0; i < h; i++) ys[i] = spread(i, false);
    return {xs, ys};
}
static u32 rgba(u32 r, u32 g, u32 b, u32 a) { return r | g << 8 | b << 16 | a << 24; }
static u8 x4(u32 v) { return u8((v & 15) * 17); }
static u8 x5(u32 v) { v &= 31; return u8(v << 3 | v >> 2); }
static u8 x6(u32 v) { v &= 63; return u8(v << 2 | v >> 4); }
static u8 sbyte(u8 v) { return u8(std::max(0, int(i8(v))) * 255 / 127); }

// The swizzle names give the parts from the top of the word down.
static u32 order4(u32 c0, u32 c1, u32 c2, u32 c3, u32 sw) { // c0 lowest
    switch (sw) { case 0: return rgba(c0, c1, c2, c3); case 1: return rgba(c2, c1, c0, c3); case 2: return rgba(c3, c2, c1, c0); case 3: return rgba(c1, c2, c3, c0);
    case 4: return rgba(c0, c1, c2, 255); case 5: return rgba(c2, c1, c0, 255); case 6: return rgba(c3, c2, c1, 255); default: return rgba(c1, c2, c3, 255); }
}
static u32 order3(u32 c0, u32 c1, u32 c2, u32 sw) { return sw == 0 ? rgba(c0, c1, c2, 255) : rgba(c2, c1, c0, 255); }
static u32 order2(u32 r, u32 g, u32 sw) { // GR, 00GR, GRRR, RGGG, GRGR, 00RG
    switch (sw) { case 0: return rgba(r, g, 0, 255); case 1: return rgba(r, g, 0, 0); case 2: return rgba(r, r, r, g); case 3: return rgba(g, g, g, r); case 4: return rgba(r, g, r, g); default: return rgba(g, r, 0, 0); }
}
static u32 order1(u32 r, u32 sw) { // R, 000R, 111R, RRRR, 0RRR, 1RRR, R000, R111
    switch (sw) { case 0: return rgba(r, 0, 0, 255); case 1: return rgba(r, 0, 0, 0); case 2: return rgba(r, 255, 255, 255); case 3: return rgba(r, r, r, r); case 4: return rgba(r, r, r, 0); case 5: return rgba(r, r, r, 255); case 6: return rgba(0, 0, 0, r); default: return rgba(255, 255, 255, r); }
}
static u32 texel(u32 b, u32 sw, const u8* p) {
    u16 h; std::memcpy(&h, p, bits_per_pixel(b) >= 16 ? 2 : 1);
    switch (b) {
    case U8: return order1(p[0], sw);
    case U4444: return order4(x4(h), x4(h >> 4), x4(h >> 8), x4(h >> 12), sw);
    case U8332: return rgba((h >> 5 & 7) * 255 / 7, (h >> 2 & 7) * 255 / 7, (h & 3) * 85, h >> 8);
    case U1555: return sw == 2 || sw == 3 || sw == 6 || sw == 7 ? order4((h & 1) * 255, x5(h >> 1), x5(h >> 6), x5(h >> 11), sw) : order4(x5(h), x5(h >> 5), x5(h >> 10), (h >> 15) * 255, sw);
    case U565: return order3(x5(h), x6(h >> 5), x5(h >> 11), sw);
    case U88: return order2(p[0], p[1], sw);
    case U8888: return order4(p[0], p[1], p[2], p[3], sw);
    case U888: return order3(p[0], p[1], p[2], sw); case S888: return order3(sbyte(p[0]), sbyte(p[1]), sbyte(p[2]), sw);
    default: return 0xFFFF00FF;
    }
}
// S3TC and friends: 4 x 4 blocks
static void alpha_block(const u8* p, u8 (&a)[16]) {
    u32 v[8] = {p[0], p[1]}; u64 bits = 0; for (int i = 0; i < 6; i++) bits |= u64(p[2 + i]) << (i * 8);
    if (v[0] > v[1]) for (u32 i = 1; i < 7; i++) v[i + 1] = ((7 - i) * v[0] + i * v[1] + 3) / 7; else { for (u32 i = 1; i < 5; i++) v[i + 1] = ((5 - i) * v[0] + i * v[1] + 2) / 5; v[6] = 0; v[7] = 255; }
    for (int i = 0; i < 16; i++) a[i] = u8(v[bits >> (i * 3) & 7]);
}
static void colour_block(const u8* p, bool four, u32 (&o)[16]) {
    u16 c0, c1; u32 bits; std::memcpy(&c0, p, 2); std::memcpy(&c1, p + 2, 2); std::memcpy(&bits, p + 4, 4);
    u32 a[3] = {x5(c0 >> 11), x6(c0 >> 5), x5(c0)}, b[3] = {x5(c1 >> 11), x6(c1 >> 5), x5(c1)}, c[4];
    c[0] = rgba(a[0], a[1], a[2], 255); c[1] = rgba(b[0], b[1], b[2], 255);
    if (four || c0 > c1) { c[2] = rgba((2 * a[0] + b[0] + 1) / 3, (2 * a[1] + b[1] + 1) / 3, (2 * a[2] + b[2] + 1) / 3, 255); c[3] = rgba((a[0] + 2 * b[0] + 1) / 3, (a[1] + 2 * b[1] + 1) / 3, (a[2] + 2 * b[2] + 1) / 3, 255); }
    else { c[2] = rgba((a[0] + b[0] + 1) / 2, (a[1] + b[1] + 1) / 2, (a[2] + b[2] + 1) / 2, 255); c[3] = 0; }
    for (int i = 0; i < 16; i++) o[i] = c[bits >> (i * 2) & 3];
}
// PowerVR's own compression, in both its versions, written from Khronos's Data Format Specification. Each block has two colours, and says how
// much of each a dot has. The colours are blended across from block to block, so what's between the middles of four blocks needs all four.
struct Powervr { i32 a[4], b[4]; bool hard; };          // the two colours: red, green and blue out of 31, alpha out of 15
static Powervr powervr_colours(u32 c, bool second) {
    auto five = [](u32 v, u32 n) { return i32(n == 5 ? v & 31 : n == 4 ? (v & 15) << 1 | (v >> 3 & 1) : (v & 7) << 2 | (v >> 1 & 3)); };
    Powervr r; r.hard = second && c >> 15 & 1; const bool ob = c >> 31, oa = second ? ob : c >> 15 & 1; const u32 d = c >> 16;
    if (oa) { r.a[0] = five(c >> 10, 5); r.a[1] = five(c >> 5, 5); r.a[2] = five(c >> 1, 4); r.a[3] = 15; } else { r.a[0] = five(c >> 8, 4); r.a[1] = five(c >> 4, 4); r.a[2] = five(c >> 1, 3); r.a[3] = i32(c >> 12 & 7) << 1; }
    if (ob) { r.b[0] = five(d >> 10, 5); r.b[1] = five(d >> 5, 5); r.b[2] = five(d, 5); r.b[3] = 15; } else { r.b[0] = five(d >> 8, 4); r.b[1] = five(d >> 4, 4); r.b[2] = five(d, 4); r.b[3] = i32(d >> 12 & 7) << 1 | second; }
    return r;
}
static bool powervr(u32 base, const u8* src, u32 size, bool swizzled, u32 w, u32 h, u32* out) {
    const u32 bw = block_width(base), W = (w + bw - 1) / bw, H = (h + 3) / 4; const bool second = base >= PVRTII2;
    std::vector<Powervr> c(size_t(W) * H); std::vector<u8> weight(size_t(W) * bw * H * 4), flat(size_t(W) * H); const u32 across = W * bw, down = H * 4; // weight: how much of the second colour, in eighths; 16 more if it's clear
    auto [xs, ys] = morton(pow2(W), pow2(H)); static const u8 four[4] = {0, 3, 5, 8}, clear[4] = {0, 4, 20, 8};
    for (u32 y = 0; y < H; y++) for (u32 x = 0; x < W; x++) {
        const u32 off = (swizzled ? xs[x] | ys[y] : y * W + x) * 8; if (off + 8 > size) return false;
        u32 bits, colours; std::memcpy(&bits, src + off, 4); std::memcpy(&colours, src + off + 4, 4); c[size_t(y) * W + x] = powervr_colours(colours, second); const bool mode = colours & 1;
        u8* to = &weight[size_t(y) * 4 * across + x * bw];
        if (bw == 4) for (u32 i = 0; i < 16; i++, bits >>= 2) to[i / 4 * across + i % 4] = (mode ? clear : four)[bits & 3];
        else if (!mode) for (u32 i = 0; i < 32; i++, bits >>= 1) to[i / 8 * across + i % 8] = bits & 1 ? 8 : 0;
        else { // every other dot, and the ones between are worked out below: from all round (1), from the sides (2), or from above and below (3)
            flat[size_t(y) * W + x] = !(bits & 1) ? 1 : bits >> 20 & 1 ? 3 : 2;
            if (bits & 1) bits = (bits & ~(1u << 20)) | (bits >> 21 & 1) << 20;
            bits = (bits & ~1u) | (bits >> 1 & 1);
            for (u32 i = 0; i < 16; i++, bits >>= 2) { const u32 r = i / 4; to[r * across + (i % 4) * 2 + (r & 1)] = four[bits & 3]; }
        }
    }
    if (bw == 8) for (u32 y = 0; y < down; y++) for (u32 x = (y & 1) ^ 1; x < across; x += 2) if (const u32 k = flat[size_t(y / 4) * W + x / 8]) {
        auto at = [&](u32 u, u32 v) { return u32(weight[size_t(v % down) * across + u % across]); }; const u32 side = at(x + across - 1, y) + at(x + 1, y), stack = at(x, y + down - 1) + at(x, y + 1);
        weight[size_t(y) * across + x] = u8(k == 1 ? (side + stack + 2) / 4 : k == 2 ? (side + 1) / 2 : (stack + 1) / 2);
    }
    const i32 shift = bw == 8 ? 1 : 0, bwi = i32(bw); // a blend of 5-bit colours by 4 x 4 (or 8 x 4), as 8 bits
    for (i32 ry = -1; ry < i32(H); ry++) for (i32 rx = -1; rx < i32(W); rx++) { // what's between four blocks' middles
        const u32 x0 = u32(rx + i32(W)) % W, x1 = u32(rx + 1) % W, y0 = u32(ry + i32(H)) % H, y1 = u32(ry + 1) % H;
        const Powervr &p = c[size_t(y0) * W + x0], &q = c[size_t(y0) * W + x1], &r = c[size_t(y1) * W + x0], &s = c[size_t(y1) * W + x1];
        for (i32 v = 0; v < 4; v++) {
            const i32 y = ry * 4 + 2 + v; if (y < 0 || y >= i32(h)) continue;
            i32 la[4], lb[4], ra[4], rb[4]; for (int i = 0; i < 4; i++) { la[i] = p.a[i] * (4 - v) + r.a[i] * v; lb[i] = p.b[i] * (4 - v) + r.b[i] * v; ra[i] = q.a[i] * (4 - v) + s.a[i] * v; rb[i] = q.b[i] * (4 - v) + s.b[i] * v; }
            for (i32 u = 0; u < bwi; u++) {
                const i32 x = rx * bwi + bwi / 2 + u; if (x < 0 || x >= i32(w)) continue;
                i32 A[4], B[4];
                if (p.hard) { const Powervr& o = v < 2 ? (u < bwi / 2 ? p : q) : (u < bwi / 2 ? r : s); for (int i = 0; i < 4; i++) { A[i] = o.a[i] * 4 * bwi; B[i] = o.b[i] * 4 * bwi; } } // each block keeps to itself here
                else for (int i = 0; i < 4; i++) { A[i] = la[i] * (bwi - u) + ra[i] * u; B[i] = lb[i] * (bwi - u) + rb[i] * u; }
                const i32 t = weight[size_t(y) * across + u32(x)], m = t & 15; u8 o[4];
                for (int i = 0; i < 4; i++) { const i32 up = i < 3 ? 1 + shift : shift, more = i < 3 ? 6 + shift : 4 + shift, f = (A[i] >> up) + (A[i] >> more), g = (B[i] >> up) + (B[i] >> more); o[i] = u8((f * (8 - m) + g * m) >> 3); }
                if (t & 16) o[3] = 0;
                std::memcpy(out + size_t(y) * w + u32(x), o, 4);
            }
        }
    }
    return true;
}
bool decode(const Memory& m, const Texture& t, u32 face, const Level& l, u32 n, u32 much, void* to) {
    u32* out = static_cast<u32*>(to); u8* wide = static_cast<u8*>(to); const u32 each_wide = much == 2 ? 16 : 8;
    u32 b = t.base(), sw = t.swizzle(), w = l.width, h = l.height, bits = bits_per_pixel(b), type = t.type();
    if (!bits) return false;
    const u32 size = l.bytes, across = row_pixels(t, w, n); const u8* src = m.host(t.data() + (face ? face_bytes(levels(t)) * face : 0) + l.at, size);
    if (b >= PVRT2 && b <= PVRTII4) {
        if (!powervr(b, src, size, type != Texture::Linear && type != Texture::LinearStrided, w, h, out)) return false;
        if (sw & 7) for (size_t i = 0; i < size_t(w) * h; i++) { const u32 v = out[i]; out[i] = order4(v & 255, v >> 8 & 255, v >> 16 & 255, v >> 24, sw); }
        return true;
    }
    if (blocks(b)) {
        bool swiz = type != Texture::Linear && type != Texture::LinearStrided; u32 bw = (across + 3) / 4, bh = (h + 3) / 4, each = bits * 2;
        auto [xs, ys] = morton(pow2(bw), pow2(bh));
        for (u32 by = 0; by < bh; by++) for (u32 bx = 0; bx < (w + 3) / 4; bx++) {
            u32 off = (swiz ? xs[bx] | ys[by] : by * bw + bx) * each; if (off + each > size) continue;
            const u8* p = src + off; u32 c[16]; u8 a[16], g[16];
            if (b == UBC1) colour_block(p, false, c);
            else if (b == UBC2) { colour_block(p + 8, true, c); for (int i = 0; i < 16; i++) c[i] = (c[i] & 0xFFFFFF) | u32(x4(p[i / 2] >> (i & 1) * 4)) << 24; }
            else if (b == UBC3) { colour_block(p + 8, true, c); alpha_block(p, a); for (int i = 0; i < 16; i++) c[i] = (c[i] & 0xFFFFFF) | u32(a[i]) << 24; }
            else if (b == UBC4 || b == SBC4) { alpha_block(p, a); for (int i = 0; i < 16; i++) c[i] = order1(a[i], sw); }
            else { alpha_block(p, a); alpha_block(p + 8, g); for (int i = 0; i < 16; i++) c[i] = order2(a[i], g[i], sw); }
            if (b <= UBC3 && sw & 1 && sw < 4) for (u32& v : c) v = (v & 0xFF00FF00) | (v >> 16 & 255) | (v & 255) << 16;
            for (u32 y = 0; y < 4 && by * 4 + y < h; y++) for (u32 x = 0; x < 4 && bx * 4 + x < w; x++) out[(by * 4 + y) * w + bx * 4 + x] = c[y * 4 + x];
        }
        return true;
    }
    if (b == YUV420P2 || b == YUV420P3) {
        u32 stride = across; const u8 *uv = src + stride * h, *v2 = uv + stride / 2 * (h / 2);
        for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) {
            u32 cx = x / 2, cy = y / 2; int Y = src[y * stride + x] - 16, U, V;
            if (b == YUV420P2) { const u8* c = uv + cy * stride + cx * 2; U = c[0]; V = c[1]; } else { U = uv[cy * stride / 2 + cx]; V = v2[cy * stride / 2 + cx]; }
            if (!(sw & 1)) std::swap(U, V); // (as with other formats, the name gives the parts from the top down: YVU has U first in memory)
            U -= 128; V -= 128; auto c = [](int v) { return u32(std::clamp((v + 128) >> 8, 0, 255)); };
            out[y * w + x] = rgba(c(298 * Y + 409 * V), c(298 * Y - 100 * U - 208 * V), c(298 * Y + 516 * U), 255);
        }
        return true;
    }
    u32 pal[256];
    if (b == P8 || b == P4) { u32 k = b == P8 ? 256 : 16; const u8* p = m.host(t.palette(), k * 4); for (u32 i = 0; i < k; i++) pal[i] = texel(U8888, sw, p + i * 4); }
    u32 px = bits / 8, row = type == Texture::LinearStrided ? t.stride() : across * bits / 8;
    auto get = [&](u32 off_px, const u8* base) { return b == P8 ? pal[base[off_px]] : b == P4 ? pal[base[off_px / 2] >> (off_px & 1) * 4 & 15] : texel(b, sw, base + off_px * px); };
    if (much == 3) { // one float each: whole rows at a time where they're kept so
        auto run = [&](size_t i, size_t from, u32 k) {
            const u8* p = src + from; u32* o = out + i;
            if (b == F32) std::memcpy(o, p, k * 4); else if (b == F32M) { std::memcpy(o, p, k * 4); for (u32 j = 0; j < k; j++) o[j] &= 0x7FFFFFFF; } // (the top bit is a mask)
            else if (b == U16) for (u32 j = 0; j < k; j++) { u16 v; std::memcpy(&v, p + j * 2, 2); float f = float(double(v) / 65535); std::memcpy(o + j, &f, 4); }
            else for (u32 j = 0; j < k; j++) { u32 v; std::memcpy(&v, p + j * 4, 4); float f = float(double(v & 0xFFFFFF) / 0xFFFFFF); std::memcpy(o + j, &f, 4); }
        };
        if (type == Texture::Linear || type == Texture::LinearStrided) { if (row < w * px) return false; for (u32 y = 0; y < h; y++) run(size_t(y) * w, size_t(y) * row, w); }
        else if (type == Texture::Tiled) { for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x += 32) run(size_t(y) * w + x, size_t((y / 32 * (across / 32) + x / 32) * 1024 + (y & 31) * 32) * px, std::min(32u, w - x)); }
        else { auto [xs, ys] = morton(across, column_pixels(t, h, n)); for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) run(size_t(y) * w + x, size_t(xs[x] | ys[y]) * px, 1); }
        return true;
    }
    if (much) { // the same places, but each pixel's bigger
        auto put = [&](size_t i, const u8* p) { wide_texel(b, sw, p, much, wide + i * each_wide); };
        if (type == Texture::Linear || type == Texture::LinearStrided) {
            if (row < w * px) return false;
            for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) put(size_t(y) * w + x, src + size_t(y) * row + x * px);
        } else if (type == Texture::Tiled) { for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) put(size_t(y) * w + x, src + size_t((y / 32 * (across / 32) + x / 32) * 1024 + (y & 31) * 32 + (x & 31)) * px); }
        else { auto [xs, ys] = morton(across, column_pixels(t, h, n)); for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) put(size_t(y) * w + x, src + size_t(xs[x] | ys[y]) * px); }
        return true;
    }
    switch (type) {
    case Texture::Linear: case Texture::LinearStrided:
        if (type == Texture::LinearStrided && row < w * bits / 8) return false;
        for (u32 y = 0; y < h; y++) {
            const u8* s = src + size_t(y) * row; u32* d = out + size_t(y) * w;
            if (b == U8888 && sw == 0) std::memcpy(d, s, w * 4);
            else if (b == U8888 && sw == 1) for (u32 x = 0; x < w; x++) { u32 v; std::memcpy(&v, s + x * 4, 4); d[x] = (v & 0xFF00FF00) | (v >> 16 & 255) | (v & 255) << 16; }
            else for (u32 x = 0; x < w; x++) d[x] = get(x, s);
        }
        return true;
    case Texture::Tiled: { // 32 x 32 tiles, each in rows
        u32 tiles = across / 32;
        for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) out[y * w + x] = get((y / 32 * tiles + x / 32) * 1024 + (y & 31) * 32 + (x & 31), src);
        return true; }
    default: {
        auto [xs, ys] = morton(across, column_pixels(t, h, n));
        for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) out[y * w + x] = get(xs[x] | ys[y], src);
        return true; }
    }
}

// ---- Drawing surfaces. The base format is bits 31:28 and 24:23; the order of the colours, 21:20.
static u32 surface_base(u32 f) { return f & 0xF1800000; }
static u32 surface_px(u32 f) { switch (surface_base(f)) { case 0: return 4; case 0x30000000: case 0x40000000: case 0x50000000: return 2; case 0x80800000: return 1; default: return wide_surface_bytes(f); } }
u32 surface_pixel(u32 f) { return surface_px(f); }
bool surface_known(u32 f) { return surface_px(f) != 0; }
template <class F> static void each_pixel(const Surface& s, F f) {
    u32 px = surface_px(s.format), type = s.type >> 26;
    if (type == 2) { auto [xs, ys] = morton(pow2(s.width), pow2(s.height)); for (u32 y = 0; y < s.height; y++) for (u32 x = 0; x < s.width; x++) f(y * s.width + x, (xs[x] | ys[y]) * px); }
    else if (type == 1) { u32 t = (s.stride + 31) / 32; for (u32 y = 0; y < s.height; y++) for (u32 x = 0; x < s.width; x++) f(y * s.width + x, ((y / 32 * t + x / 32) * 1024 + (y & 31) * 32 + (x & 31)) * px); }
    else for (u32 y = 0; y < s.height; y++) for (u32 x = 0; x < s.width; x++) f(y * s.width + x, (y * s.stride + x) * px);
}
u32 surface_bytes(const Surface& s) {
    u32 px = surface_px(s.format), type = s.type >> 26;
    if (type == 2) return pow2(s.width) * pow2(s.height) * px;
    if (type == 1) return (s.stride + 31) / 32 * ((s.height + 31) / 32) * 1024 * px;
    return (s.stride * (s.height - 1) + s.width) * px;
}
void load_surface(const Memory& m, const Surface& s, u32 much, void* to) {
    u32* out = static_cast<u32*>(to);
    if (much == RAW) { const u8* from = m.host(s.data, surface_bytes(s)); return each_pixel(s, [&](u32 i, u32 o) { std::memcpy(static_cast<u8*>(to) + size_t(i) * 8, from + o, 8); }); }
    if (much) { const u8* from = m.host(s.data, surface_bytes(s)); u8* w = static_cast<u8*>(to); return each_pixel(s, [&](u32 i, u32 o) { wide_load(s.format & 0xF1B00000, from + o, much, w + size_t(i) * (much == 2 ? 16 : 8)); }); }
    const u8* src = m.host(s.data, surface_bytes(s)); u32 sw = s.format >> 20 & 3, b = surface_base(s.format);
    if (!b && !sw && !s.type) { for (u32 y = 0; y < s.height; y++) std::memcpy(out + size_t(y) * s.width, src + size_t(y) * s.stride * 4, s.width * 4); return; }
    u32 t = b == 0 ? u32(U8888) : b == 0x30000000 ? u32(U565) : b == 0x40000000 ? u32(U1555) : b == 0x50000000 ? u32(U4444) : u32(U8);
    each_pixel(s, [&](u32 i, u32 o) { out[i] = texel(t, sw, src + o); });
}
void store_surface(const Memory& m, const Surface& s, u32 much, const void* what) {
    const u32* in = static_cast<const u32*>(what);
    if (much == RAW) { u8* into = m.host(s.data, surface_bytes(s)); return each_pixel(s, [&](u32 i, u32 o) { std::memcpy(into + o, static_cast<const u8*>(what) + size_t(i) * 8, 8); }); }
    if (much) { u8* into = m.host(s.data, surface_bytes(s)); const u8* w = static_cast<const u8*>(what); return each_pixel(s, [&](u32 i, u32 o) { wide_store(s.format & 0xF1B00000, w + size_t(i) * (much == 2 ? 16 : 8), much, into + o); }); }
    u8* dst = m.host(s.data, surface_bytes(s)); u32 sw = s.format >> 20 & 3, b = surface_base(s.format);
    if (!b && !s.type && sw < 2) {
        for (u32 y = 0; y < s.height; y++) {
            u32* d = reinterpret_cast<u32*>(dst + size_t(y) * s.stride * 4); const u32* i = in + size_t(y) * s.width;
            if (!sw) std::memcpy(d, i, s.width * 4); else for (u32 x = 0; x < s.width; x++) { u32 v = i[x]; d[x] = (v & 0xFF00FF00) | (v >> 16 & 255) | (v & 255) << 16; }
        }
        return;
    }
    auto put16 = [&](u32 o, u32 v) { u16 h = u16(v); std::memcpy(dst + o, &h, 2); };
    each_pixel(s, [&](u32 i, u32 o) {
        u32 v = in[i], r = v & 255, g = v >> 8 & 255, bl = v >> 16 & 255, a = v >> 24;
        if (b == 0x30000000) { if (sw & 1) std::swap(r, bl); return put16(o, r >> 3 | g >> 2 << 5 | bl >> 3 << 11); }
        if (b == 0x80800000) { dst[o] = u8(sw & 1 ? a : r); return; }
        u32 c[4]; switch (sw) { case 0: c[0] = r; c[1] = g; c[2] = bl; c[3] = a; break; case 1: c[0] = bl; c[1] = g; c[2] = r; c[3] = a; break; case 2: c[0] = a; c[1] = bl; c[2] = g; c[3] = r; break; default: c[0] = a; c[1] = r; c[2] = g; c[3] = bl; }
        if (b == 0) { u32 w = rgba(c[0], c[1], c[2], c[3]); std::memcpy(dst + o, &w, 4); }
        else if (b == 0x50000000) put16(o, c[0] >> 4 | c[1] >> 4 << 4 | c[2] >> 4 << 8 | c[3] >> 4 << 12);
        else if (sw < 2) put16(o, c[0] >> 3 | c[1] >> 3 << 5 | c[2] >> 3 << 10 | c[3] >> 7 << 15);
        else put16(o, c[0] >> 7 | c[1] >> 3 << 1 | c[2] >> 3 << 6 | c[3] >> 3 << 11);
    });
}

// ---- Distances: 32-bit floats, 24 bits with the stencil above them, or 16 bits
static u32 depth_px(u32 f) { return f == 0x02444000 ? 2 : f == 0x44000 || f == 0x66000 || f == 0xCC000 || f == 0xEE000 || f == 0x01266000 ? 4 : 0; }
bool depth_known(u32 f) { return depth_px(f) != 0; }
// Programs put the next thing straight after the rows that they asked for. Tiles are 32 high, so the last ones can reach into that, but
// only with dots that programs don't use: those are left alone.
u32 depth_size(const DepthSurface& s, u32, u32 h) { return s.stride * h * depth_px(s.format); }
template <class F> static void each_depth(const Memory& m, const DepthSurface& s, u32 w, u32 h, F f) {
    u32 px = depth_px(s.format), across = (s.stride + 31) / 32; w = std::min(w, s.stride);
    const u32 all = s.stride * h; u8* p = m.host(s.data, all * px);
    for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) if (const u32 at = s.tiled ? (y / 32 * across + x / 32) * 1024 + (y & 31) * 32 + (x & 31) : y * s.stride + x; at < all) f(p + at * px, y, x);
}
void load_depth(const Memory& m, const DepthSurface& s, u32 w, u32 h, float* out) {
    std::fill(out, out + size_t(w) * h, 1.f);
    each_depth(m, s, w, h, [&](const u8* p, u32 y, u32 x) {
        float& o = out[size_t(y) * w + x]; u32 v = 0; std::memcpy(&v, p, depth_px(s.format));
        if (s.format == 0x02444000) o = float(v) / 65535.f; else if (s.format == 0x01266000) o = float(v & 0xFFFFFF) / 16777215.f; else { v &= 0x7FFFFFFF; std::memcpy(&o, &v, 4); }
        if (!(o >= 0 && o <= 1)) o = o > 1 ? 1.f : 0.f; });
}
void store_depth(const Memory& m, const DepthSurface& s, u32 w, u32 h, const float* in) {
    if (s.format != 0x01266000) { // a run at a time
        const u32 px = depth_px(s.format);
        const u32 across = (s.stride + 31) / 32, wide = std::min(w, s.stride), step = s.tiled ? 32 : std::max(1u, wide); u8* p = m.host(s.data, depth_size(s, w, h));
        for (u32 y = 0; y < h; y++) for (u32 x = 0; x < wide; x += step) {
            const u32 at = s.tiled ? (y / 32 * across + x / 32) * 1024 + (y & 31) * 32 : y * s.stride; const float* from = in + size_t(y) * w + x; const u32 n = std::min(step, wide - x); if (at + n > s.stride * h) continue; u8* to = p + size_t(at) * px;
            if (px == 4) std::memcpy(to, from, n * 4); else for (u32 i = 0; i < n; i++) { u16 v = u16(i32(from[i] * 65535.f + .5f)); std::memcpy(to + i * 2, &v, 2); }
        }
        return;
    }
    each_depth(m, s, w, h, [&](u8* p, u32 y, u32 x) {
        float d = in[size_t(y) * w + x]; u32 v;
        if (s.format == 0x02444000) v = u32(d * 65535.f + .5f); else if (s.format == 0x01266000) { std::memcpy(&v, p, 4); v = (v & 0xFF000000) | u32(double(d) * 16777215. + .5); } else std::memcpy(&v, &d, 4);
        std::memcpy(p, &v, depth_px(s.format)); });
}
}
