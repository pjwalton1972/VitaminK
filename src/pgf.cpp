// SPDX-License-Identifier: GPL-3.0-or-later
#include "pgf.h"
#include <algorithm>

u32 Pgf::bits(u64 at, u32 n) const { u64 v = 0; size_t i = size_t(at / 8); for (u32 k = 0; k < 5 && i + k < b_->size(); k++) v |= u64((*b_)[i + k]) << (k * 8); return u32(v >> (at & 7) & ((1ull << n) - 1)); }
static i32 sign(u32 v, u32 n) { return i32(v << (32 - n)) >> (32 - n); }

Pgf::Pgf(std::shared_ptr<Bytes> file) : b_(std::move(file)) {
    const Bytes& b = *b_; if (b.size() < 0x188 || std::memcmp(&b[4], "PGF0", 4)) throw Error("not a .pgf font");
    auto r16 = [&](size_t o) { return bits(o * 8, 16); }; auto r32 = [&](size_t o) { return bits(o * 8, 32); }; auto text = [&](size_t o) { const char* p = reinterpret_cast<const char*>(&b[o]); return std::string(p, strnlen(p, 64)); };
    u64 at = r16(2); u32 rev = r32(8); chars_ = r32(0x10); count = r32(0x14); map_bits_ = r32(0x18); where_bits_ = r32(0x1C); shadows = r32(0x16C); u32 shadow_bits = r32(0x170); first_ = r16(0xB6);
    if (!count || count > 65536 || chars_ > 65536 || shadows > 65536 || !map_bits_ || map_bits_ > 32 || !where_bits_ || where_bits_ > 32 || shadow_bits > 32 || at < 0x188) throw Error("a damaged .pgf font");
    h = float(i32(r32(0x24))) / 64; v = float(i32(r32(0x28))) / 64; hres = float(i32(r32(0x2C))) / 64; vres = float(i32(r32(0x30))) / 64; name = text(0x35); style = text(0x75);
    static const u8 order[10] = {8, 9, 0, 1, 2, 3, 4, 5, 6, 7}; for (u32 i = 0; i < 10; i++) most[i] = i32(r32(0xD4 + order[i] * 4)); most_w = u16(r16(0xFC)); most_h = u16(r16(0xFE));
    for (u32 t = 0; t < 4; t++) for (u32 i = 0, n = b[0x102 + t]; i < n; i++, at += 8) table_[t].push_back({i32(r32(size_t(at))), i32(r32(size_t(at + 4)))});
    auto pad = [](u64 n, u32 each) { return (n * each + 31) / 32 * 4; };
    at += pad(shadows, shadow_bits);
    if (rev == 3) { // the letters it has, as ranges: these, then the shadows'
        u32 n = r16(0x18C), m = r16(0x194); for (u32 i = 0; i < n; i++) ranges_.push_back({u16(r16(size_t(at + i * 4))), u16(r16(size_t(at + i * 4 + 2)))}); at += (u64(n) + m) * 4; }
    map_ = at * 8; at += pad(chars_, map_bits_); where_ = at * 8; at += pad(count, where_bits_); data_ = at * 8;
    if (at >= b.size()) throw Error("a damaged .pgf font");
}
bool Pgf::glyph(u32 c, Glyph& g) const {
    u32 i = ~0u; if (ranges_.empty()) { if (c >= first_) i = c - first_; } else { u32 n = 0; for (auto& r : ranges_) { if (c >= r[0] && c < u32(r[0]) + r[1]) { i = n + c - r[0]; break; } n += r[1]; } }
    if (i >= chars_) return false;
    u32 n = bits(map_ + u64(i) * map_bits_, map_bits_); if (n >= count) return false;
    u64 at = data_ + u64(bits(where_ + u64(n) * where_bits_, where_bits_)) * 32; if (at / 8 >= b_->size()) return false;
    auto take = [&](u32 k) { u32 x = bits(at, k); at += k; return x; };
    take(14); g.w = take(7); g.h = take(7); g.left = sign(take(7), 7); g.top = sign(take(7), 7); u32 flags = take(6); take(16); // (the last is about its shadow)
    i32 v[4][2]; for (u32 t = 0; t < 4; t++) for (u32 k = 0, x = flags >> (t + 2) & 1 ? take(8) : ~0u; k < 2; k++) v[t][k] = x == ~0u ? i32(take(32)) : x < table_[t].size() ? table_[t][x][k] : 0; // size, x, y, how far to go
    const i32 m[10] = {v[0][0], v[0][1], v[2][0], i32(u32(v[2][0]) - u32(v[0][1])), v[1][0], v[2][0], v[1][1], v[2][1], v[3][0], v[3][1]}; std::copy(m, m + 10, g.m);
    if (!(flags & 3)) g.w = g.h = 0;
    g.rows = (flags & 3) != 2; g.parts = (flags & 3) == 3; g.pixels = at; return true;
}
void Pgf::draw(const Glyph& g, const Dot& dot, bool whole) const { // runs of one shade, or of different ones
    u32 n = g.w * g.h, i = 0; u64 at = g.pixels; const u64 end = u64(b_->size()) * 8;
    if (g.parts) { // Korean syllables are up to three others, one on another
        for (u32 k = 0; k < 3 && whole; k++) { Glyph o; u32 c = bits(at + k * 16, 16); if (c && glyph(c, o) && !o.parts) draw(o, [&](i32 x, i32 y, u8 v) { dot(x + o.left - g.left, y + g.top - o.top, v); }, false); }
        return; }
    auto put = [&](u32 v) { if (i < n) { if (v) dot(i32(g.rows ? i % g.w : i / g.h), i32(g.rows ? i / g.w : i % g.h), u8(v)); i++; } };
    while (i < n && at < end) { u32 k = bits(at, 4); at += 4; if (k < 8) { u32 v = bits(at, 4); at += 4; for (k++; k; k--) put(v); } else for (k = 16 - k; k && at < end; k--) { put(bits(at, 4)); at += 4; } }
}
