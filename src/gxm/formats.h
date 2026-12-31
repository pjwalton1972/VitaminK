// SPDX-License-Identifier: GPL-3.0-or-later
// What the texture code and the wide pixels share.
#pragma once
#include "texture.h"

namespace gxm {
enum : u32 { U8 = 0, S8, U4444, U8332, U1555, U565, S556, U88, S88, U16, S16, F16, U8888, S8888, U2101010, U1616, S1616, F1616, F32, F32M, X8S8S8U8, X8U24, U32 = 0x17, S32, SE5M9, F111110, F16X4, U16X4, S16X4, F3232, U3232,
    PVRT2 = 0x80, PVRT4, PVRTII2, PVRTII4, UBC1 = 0x85, UBC2, UBC3, UBC4, SBC4, UBC5, SBC5, YUV420P2 = 0x90, YUV420P3, P4 = 0x94, P8, U888 = 0x98, S888, U2F10 };
float from_half(u16 h);
u16 to_half(float f);
// One pixel, to four 16-bit floats (much: 1) or 32-bit ones (2)
void wide_texel(u32 base, u32 swizzle, const u8* p, u32 much, u8* out);
const char* one_order(u32 swizzle); // for pixels of one part: where red, green, blue and alpha come from
bool read_as_drawn(u32 format, u32 base, u32 swizzle, char (&order)[4]); // whether a texture has a surface's own layout, and which of its colours go where: 0 to 3, or z(ero) or o(ne)
u32 wide_surface_bytes(u32 format); // 0 if it isn't one of these
void wide_load(u32 format, const u8* p, u32 much, u8* out);
void wide_store(u32 format, const u8* in, u32 much, u8* p);
}
