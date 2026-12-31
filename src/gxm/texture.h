// SPDX-License-Identifier: GPL-3.0-or-later
// Textures and drawing surfaces as the Vita keeps them in memory, to and from plain RGBA.
#pragma once
#include <cmath>
#include <algorithm>
#include "../memory.h"

namespace gxm {
// Texture control words. (This layout is the one in the public Vita SDK headers.)
struct Texture {
    u32 w[4]{};
    enum Type : u32 { Swizzled = 0, Cube = 2, Linear = 3, Tiled = 4, SwizzledArbitrary = 5, LinearStrided = 6, CubeArbitrary = 7 };
    u32 type() const { return w[1] >> 29; }
    u32 base() const { return (w[0] >> 31) << 7 | (w[1] >> 24 & 31); }          // the top byte of SceGxmTextureFormat
    u32 swizzle() const { return w[3] >> 28 & 7; }
    u32 format() const { return base() << 24 | swizzle() << 12; }
    bool pow2() const { return type() == Swizzled || type() == Cube; }
    u32 width() const { return pow2() ? 1u << (w[1] >> 16 & 15) : (w[1] >> 12 & 0xFFF) + 1; }
    u32 height() const { return pow2() ? 1u << (w[1] & 15) : (w[1] & 0xFFF) + 1; }
    u32 data() const { return w[2] & ~3u; }
    u32 palette() const { return (w[3] & 0x3FFFFFF) << 6; }
    u32 stride() const { return ((w[0] >> 9 & 7) | (w[0] >> 17 & 0x3FF) << 3 | (w[0] >> 1 & 3) << 13) * 4 + 4; } // bytes; strided ones only
    u32 u_mode() const { return w[0] >> 6 & 7; }
    u32 v_mode() const { return w[0] >> 3 & 7; }
    u32 mag() const { return w[0] >> 12 & 3; }
    u32 min() const { return type() == LinearStrided ? mag() : w[0] >> 10 & 3; }
    u32 mips() const { u32 n = type() == LinearStrided ? 0 : w[0] >> 17 & 15; return n == 15 ? 1 : n + 1; } // (asked for none at all, it's 15)
    bool mip_blend() const { return type() != LinearStrided && (w[0] >> 9 & 1); }
    // The Vita reckons how much smaller a texture's drawn from the power of two below its size.
    float bias() const { if (type() == LinearStrided) return 0; u32 n = std::max(width(), height()), p = 1; while (p * 2 <= n) p *= 2; return float(i32(w[0] >> 21 & 63) - 31) / 8 + std::log2(float(p) / float(n)); }
    bool cube() const { return type() == Cube || type() == CubeArbitrary; } bool curved() const { return w[0] >> 27 & 3; } // colours are kept as sRGB
};
struct Level { u32 width, height, at, bytes; }; // one size of a texture
u32 bits_per_pixel(u32 base);                    // 0: we don't know this one
std::vector<Level> levels(const Texture& t);     // of one face; none if the format isn't known
u32 face_bytes(const std::vector<Level>& l);     // from one face to the next
// How much detail a texture or surface format has: 0 fits in RGBA8, 1 in 16-bit floats, and 2 needs 32-bit ones.
u32 detail(u32 base);
u32 surface_detail(u32 format);
// Gives one level of one face, in that much detail. False if the format isn't handled.
bool decode(const Memory& m, const Texture& t, u32 face, const Level& l, u32 n, u32 much, void* out); // n: which level

static constexpr u32 RAW = 4; // the most detail there is: two words, just as they are
struct Surface { u32 data = 0, format = 0, type = 0, width = 0, height = 0, stride = 0; bool curved = false; }; // stride in pixels; curved: colours are written as sRGB
struct DepthSurface { u32 data = 0, format = 0, stride = 0; bool tiled = false, load = false, store = false; };
bool depth_known(u32 format);
u32 depth_size(const DepthSurface& s, u32 w, u32 h);
void load_depth(const Memory& m, const DepthSurface& s, u32 w, u32 h, float* out);
void store_depth(const Memory& m, const DepthSurface& s, u32 w, u32 h, const float* in);
bool surface_known(u32 format);
u32 surface_pixel(u32 format);                    // bytes
u32 surface_bytes(const Surface& s);
void load_surface(const Memory& m, const Surface& s, u32 much, void* pixels);
void store_surface(const Memory& m, const Surface& s, u32 much, const void* pixels);
u64 hash(const u8* p, size_t n);
}
