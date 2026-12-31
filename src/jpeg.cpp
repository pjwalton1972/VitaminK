// SPDX-License-Identifier: GPL-3.0-or-later
#include "jpeg.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace jpeg {
namespace {
const u8 ORDER[64] = {0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
// The standard's examples of tables (its annex K), which moving JPEG leaves out of its pictures
const u8 QUANT[2][64] = {
    {16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87, 80, 62, 18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99},
    {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99}};
struct Lengths { u8 count[16]; Bytes values; };
const Lengths STANDARD[4] = { // brightness and colour, for the averages and then for the rest
    {{0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0}, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}},
    {{0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0}, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}},
    {{0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D}, {0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA}},
    {{0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77}, {0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA}}};

struct Waves { float c[8][8]; Waves() { for (int u = 0; u < 8; u++) for (int x = 0; x < 8; x++) c[u][x] = float(std::cos((2 * x + 1) * u * M_PI / 16) * (u ? 0.5 : std::sqrt(0.125))); } };
const Waves W;
void spread(const float* in, u8* out, u32 stride) { // from waves to dots
    float t[64]; for (int v = 0; v < 8; v++) for (int x = 0; x < 8; x++) { float s = 0; for (int u = 0; u < 8; u++) s += in[v * 8 + u] * W.c[u][x]; t[v * 8 + x] = s; }
    for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) { float s = 128.5f; for (int v = 0; v < 8; v++) s += t[v * 8 + x] * W.c[v][y]; out[u32(y) * stride + u32(x)] = u8(std::clamp(s, 0.f, 255.f)); }
}
void gather(const float* in, float* out) {
    float t[64]; for (int y = 0; y < 8; y++) for (int u = 0; u < 8; u++) { float s = 0; for (int x = 0; x < 8; x++) s += in[y * 8 + x] * W.c[u][x]; t[y * 8 + u] = s; }
    for (int v = 0; v < 8; v++) for (int u = 0; u < 8; u++) { float s = 0; for (int y = 0; y < 8; y++) s += t[y * 8 + u] * W.c[v][y]; out[v * 8 + u] = s; }
}

struct Codes {
    int least[17]{}, most[17], first[17]{}; Bytes values; bool there = false;
    void set(const u8* count, const u8* v, size_t n) {
        int code = 0, k = 0; for (int l = 1; l <= 16; l++) { least[l] = code; first[l] = k; k += count[l - 1]; code += count[l - 1]; most[l] = code - 1; code <<= 1; }
        if (size_t(k) > n) throw Error("a JPEG's table is cut short");
        values.assign(v, v + k); there = true;
    }
};
struct Bits {
    const u8 *p, *end; u32 hold = 0; int n = 0;
    int bit() { if (!n) { u8 b = 0; if (p < end) { b = *p; if (b == 0xFF) { if (p + 1 < end && !p[1]) p += 2; else b = 0; } else p++; } hold = b; n = 8; } return int(hold >> --n & 1); } // (nothing's read past a marker: what's missing is zeros)
    int get(int k) { int v = 0; while (k--) v = v << 1 | bit(); return v; }
    int value(int k) { if (!k) return 0; const int v = get(k); return v < 1 << (k - 1) ? v - (1 << k) + 1 : v; }
    int code(const Codes& c) { int v = 0; for (int l = 1; l <= 16; l++) { v = v << 1 | bit(); if (v <= c.most[l] && v >= c.least[l]) return c.values[size_t(c.first[l] + v - c.least[l])]; } throw Error("a JPEG that's damaged"); }
};
struct Out {
    Bytes& b; u32 hold = 0; int n = 0;
    void put(u32 v, int k) { while (k--) { hold = hold << 1 | (v >> k & 1); if (++n == 8) { b.push_back(u8(hold)); if (u8(hold) == 0xFF) b.push_back(0); n = 0; hold = 0; } } }
    void end() { while (n) put(1, 1); }
};
struct Book { u16 code[256]{}; u8 bits[256]{}; Book(const Lengths& l) { u32 c = 0; size_t k = 0; for (int i = 0; i < 16; i++) { for (int j = 0; j < l.count[i]; j++) { code[l.values[k]] = u16(c++); bits[l.values[k++]] = u8(i + 1); } c <<= 1; } } };
}

Planes read(const u8* d, size_t n) {
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) throw Error("this isn't a JPEG");
    float quant[4][64]{}; Codes codes[2][4]; for (int c = 0; c < 2; c++) for (int k = 0; k < 2; k++) codes[c][k].set(STANDARD[c * 2 + k].count, STANDARD[c * 2 + k].values.data(), STANDARD[c * 2 + k].values.size());
    for (int k = 0; k < 2; k++) for (int i = 0; i < 64; i++) quant[k][i] = QUANT[k][i];
    Planes r; struct Part { u8 id = 0; u32 h = 1, v = 1, q = 0, dc = 0, ac = 0; int last = 0; } part[3]; int parts = 0; u32 every = 0;
    for (size_t p = 2; p + 4 <= n;) {
        if (d[p] != 0xFF) { p++; continue; }
        const u8 m = d[p + 1]; if (m == 0xFF) { p++; continue; } p += 2; if (m == 0xD9) break; if (m == 0 || m == 1 || (m >= 0xD0 && m <= 0xD8)) continue;
        const size_t len = size_t(d[p]) << 8 | d[p + 1]; if (len < 2 || p + len > n) throw Error("a JPEG that's cut short"); const u8 *s = d + p + 2, *e = d + p + len; p += len; const size_t have = size_t(e - s);
        if (m == 0xDB) while (s < e) { const int k = *s & 3, wide = *s >> 4; s++; if (e - s < (wide ? 128 : 64)) throw Error("a JPEG's table is cut short"); for (int i = 0; i < 64; i++) { quant[k][ORDER[i]] = float(wide ? s[0] << 8 | s[1] : s[0]); s += wide ? 2 : 1; } }
        else if (m == 0xC4) while (e - s > 17) { const int c = *s >> 4 & 1, k = *s & 3; const u8* count = s + 1; codes[c][k].set(count, s + 17, size_t(e - s - 17)); s += 17 + codes[c][k].values.size(); }
        else if (m == 0xDD && have >= 2) every = u32(s[0]) << 8 | s[1];
        else if (m == 0xC0 || m == 0xC1) {
            if (have < 6 || s[0] != 8) throw Error("a JPEG of a kind that isn't read"); r.height = u32(s[1]) << 8 | s[2]; r.width = u32(s[3]) << 8 | s[4]; parts = s[5]; if ((parts != 1 && parts != 3) || have < size_t(6 + parts * 3) || !r.width || !r.height || r.width > 8192 || r.height > 8192) throw Error("a JPEG of a kind that isn't read");
            for (int i = 0; i < parts; i++) { part[i].id = s[6 + i * 3]; part[i].h = s[7 + i * 3] >> 4; part[i].v = s[7 + i * 3] & 15; part[i].q = s[8 + i * 3] & 3; }
            if (parts == 1) part[0].h = part[0].v = 1; else if (part[1].h != 1 || part[2].h != 1 || part[1].v != 1 || part[2].v != 1 || part[0].h < 1 || part[0].h > 2 || part[0].v < 1 || part[0].v > 2) throw Error("a JPEG of a kind that isn't read");
            r.h = part[0].h; r.v = part[0].v; r.grey = parts == 1;
        } else if (m >= 0xC2 && m <= 0xCF && m != 0xC8 && m != 0xCC) throw Error("a JPEG of a kind that isn't read");
        else if (m == 0xDA) {
            if (!parts || have < size_t(1 + parts * 2) || s[0] != parts) throw Error("a JPEG of a kind that isn't read");
            for (int i = 0; i < parts; i++) for (int k = 0; k < parts; k++) if (part[k].id == s[1 + i * 2]) { part[k].dc = s[2 + i * 2] >> 4 & 3; part[k].ac = s[2 + i * 2] & 3; if (!codes[0][part[k].dc].there || !codes[1][part[k].ac].there) throw Error("a JPEG that's damaged"); }
            const u32 across = (r.width + 8 * r.h - 1) / (8 * r.h), down = (r.height + 8 * r.v - 1) / (8 * r.v); std::vector<u8> whole[3]; u32 wide[3]{};
            for (int i = 0; i < parts; i++) { wide[i] = across * 8 * part[i].h; whole[i].assign(size_t(wide[i]) * down * 8 * part[i].v, 128); }
            Bits b{e, d + n}; u32 left = every;
            for (u32 my = 0; my < down; my++) for (u32 mx = 0; mx < across; mx++) {
                if (every && !left) { b.n = 0; while (b.p + 1 < b.end && !(b.p[0] == 0xFF && b.p[1] >= 0xD0 && b.p[1] <= 0xD9)) b.p++; if (b.p + 1 < b.end && b.p[1] < 0xD8) b.p += 2; for (Part& q : part) q.last = 0; left = every; }
                left--;
                for (int i = 0; i < parts; i++) for (u32 y = 0; y < part[i].v; y++) for (u32 x = 0; x < part[i].h; x++) {
                    float w[64]{}; Part& q = part[i]; const float* t = quant[q.q]; q.last += b.value(std::min(b.code(codes[0][q.dc]), 15)); w[0] = float(q.last) * t[0];
                    for (int k = 1; k < 64; k++) { const int c = b.code(codes[1][q.ac]), run = c >> 4, size = c & 15; if (!size) { if (run != 15) break; k += 15; continue; } k += run; if (k > 63) break; const int v = b.value(size); w[ORDER[k]] = float(v) * t[ORDER[k]]; }
                    spread(w, &whole[i][size_t((my * q.v + y) * 8) * wide[i] + (mx * q.h + x) * 8], wide[i]);
                }
            }
            for (int i = 0; i < 3; i++) { const u32 sw = r.stride(i), sh = r.rows(i); r.p[i].assign(size_t(sw) * sh, 128); if (i < parts) for (u32 y = 0; y < sh; y++) std::memcpy(&r.p[i][size_t(y) * sw], &whole[i][size_t(y) * wide[i]], sw); }
            return r;
        }
    }
    throw Error("a JPEG with no picture in it");
}

Planes smaller(const Planes& p, u32 shift) {
    if (!shift) return p;
    Planes r; r.h = p.h; r.v = p.v; r.grey = p.grey; const u32 k = 1u << shift; r.width = (p.width + k - 1) >> shift; r.height = (p.height + k - 1) >> shift;
    for (int i = 0; i < 3; i++) { const u32 w = r.stride(i), h = r.rows(i), sw = p.stride(i), sh = p.rows(i); r.p[i].resize(size_t(w) * h);
        for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) { u32 s = 0, n = 0; for (u32 b = y * k; b < std::min(sh, (y + 1) * k); b++) for (u32 a = x * k; a < std::min(sw, (x + 1) * k); a++) { s += p.p[i][size_t(b) * sw + a]; n++; } r.p[i][size_t(y) * w + x] = n ? u8((s + n / 2) / n) : 128; } }
    return r;
}
void to_rgba(const Planes& p, u8* out, u32 stride) {
    for (u32 y = 0; y < p.height; y++) for (u32 x = 0; x < p.width; x++) {
        const float l = p.p[0][size_t(y) * p.width + x] + 0.5f; const size_t c = size_t(y / p.v) * p.stride(1) + x / p.h; const float b = float(p.p[1][c]) - 128, r = float(p.p[2][c]) - 128; u8* o = out + (size_t(y) * stride + x) * 4;
        auto put = [](float v) { return u8(std::clamp(v, 0.f, 255.f)); }; o[0] = put(l + 1.402f * r); o[1] = put(l - 0.344136f * b - 0.714136f * r); o[2] = put(l + 1.772f * b); o[3] = 255;
    }
}
Planes from_rgba(const u8* in, u32 stride, u32 width, u32 height, bool blue_first, u32 h, u32 v) {
    Planes r; r.width = width; r.height = height; r.h = h; r.v = v; for (int i = 0; i < 3; i++) r.p[i].resize(size_t(r.stride(i)) * r.rows(i));
    auto dot = [&](u32 x, u32 y) { const u8* p = in + (size_t(y) * stride + x) * 4; std::array<float, 3> c{float(p[blue_first ? 2 : 0]), float(p[1]), float(p[blue_first ? 0 : 2])}; return c; };
    auto put = [](float x) { return u8(std::clamp(x + 0.5f, 0.f, 255.f)); };
    for (u32 y = 0; y < height; y++) for (u32 x = 0; x < width; x++) { const auto c = dot(x, y); r.p[0][size_t(y) * width + x] = put(0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2]); }
    for (u32 y = 0; y < r.rows(1); y++) for (u32 x = 0; x < r.stride(1); x++) {
        float s[3]{}, n = 0; for (u32 b = 0; b < v; b++) for (u32 a = 0; a < h; a++) if (x * h + a < width && y * v + b < height) { const auto c = dot(x * h + a, y * v + b); for (size_t i = 0; i < 3; i++) s[i] += c[i]; n++; }
        for (float& f : s) f /= std::max(n, 1.f);
        const size_t at = size_t(y) * r.stride(1) + x; r.p[1][at] = put(128 - 0.168736f * s[0] - 0.331264f * s[1] + 0.5f * s[2]); r.p[2][at] = put(128 + 0.5f * s[0] - 0.418688f * s[1] - 0.081312f * s[2]);
    }
    return r;
}

Bytes write(const Planes& p, int squeeze) {
    Bytes o; const float scale = 0.02f + float(std::clamp(squeeze, 0, 255)) / 64 * 0.28f; int quant[2][64]; for (int k = 0; k < 2; k++) for (int i = 0; i < 64; i++) quant[k][i] = std::clamp(int(float(QUANT[k][i]) * scale + 0.5f), 1, 255);
    const int parts = p.grey ? 1 : 3; const u32 h = p.grey ? 1 : p.h, v = p.grey ? 1 : p.v; auto add = [&](std::initializer_list<int> b) { for (int x : b) o.push_back(u8(x)); };
    add({0xFF, 0xD8, 0xFF, 0xE0, 0, 16, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0});
    for (int k = 0; k < 2; k++) { add({0xFF, 0xDB, 0, 67, k}); for (int i = 0; i < 64; i++) o.push_back(u8(quant[k][ORDER[i]])); }
    add({0xFF, 0xC0, 0, 8 + parts * 3, 8, int(p.height >> 8), int(p.height & 255), int(p.width >> 8), int(p.width & 255), parts}); for (int i = 0; i < parts; i++) add({i + 1, i ? 0x11 : int(h << 4 | v), i ? 1 : 0});
    for (int c = 0; c < 2; c++) for (int k = 0; k < 2; k++) { const Lengths& l = STANDARD[c * 2 + k]; const int n = 19 + int(l.values.size()); add({0xFF, 0xC4, n >> 8, n & 255, c << 4 | k}); o.insert(o.end(), l.count, l.count + 16); o.insert(o.end(), l.values.begin(), l.values.end()); }
    add({0xFF, 0xDA, 0, 6 + parts * 2, parts}); for (int i = 0; i < parts; i++) add({i + 1, i ? 0x11 : 0}); add({0, 63, 0});
    static const Book BOOK[4] = {STANDARD[0], STANDARD[1], STANDARD[2], STANDARD[3]}; Out b{o}; int last[3]{};
    auto number = [](int x, int& size) { size = 0; for (int a = std::abs(x); a; a >>= 1) size++; return u32(x < 0 ? x + (1 << size) - 1 : x); };
    for (u32 my = 0; my < (p.height + 8 * v - 1) / (8 * v); my++) for (u32 mx = 0; mx < (p.width + 8 * h - 1) / (8 * h); mx++) for (int i = 0; i < parts; i++) for (u32 by = 0; by < (i ? 1 : v); by++) for (u32 bx = 0; bx < (i ? 1 : h); bx++) {
        const u32 x0 = (mx * (i ? 1 : h) + bx) * 8, y0 = (my * (i ? 1 : v) + by) * 8, w = p.stride(i), r = p.rows(i); float in[64], out[64]; for (u32 y = 0; y < 8; y++) for (u32 x = 0; x < 8; x++) in[y * 8 + x] = float(p.p[i][size_t(std::min(y0 + y, r - 1)) * w + std::min(x0 + x, w - 1)]) - 128;
        gather(in, out); int q[64]; for (int k = 0; k < 64; k++) q[k] = std::clamp(int(std::lround(out[ORDER[k]] / float(quant[i ? 1 : 0][ORDER[k]]))), k ? -1023 : -2047, k ? 1023 : 2047);
        const Book &dc = BOOK[i ? 1 : 0], &ac = BOOK[i ? 3 : 2]; int size; u32 bits = number(q[0] - last[i], size); last[i] = q[0]; b.put(dc.code[size], dc.bits[size]); b.put(bits, size);
        int run = 0; for (int k = 1; k < 64; k++) { if (!q[k]) { run++; continue; } for (; run > 15; run -= 16) b.put(ac.code[0xF0], ac.bits[0xF0]); bits = number(q[k], size); b.put(ac.code[run << 4 | size], ac.bits[run << 4 | size]); b.put(bits, size); run = 0; } if (run) b.put(ac.code[0], ac.bits[0]);
    }
    b.end(); add({0xFF, 0xD9}); return o;
}
}
