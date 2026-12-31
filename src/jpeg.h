// SPDX-License-Identifier: GPL-3.0-or-later
// Baseline JPEG pictures, written and read from the standard (ITU-T T.81).
#pragma once
#include "common.h"
#include <vector>

namespace jpeg {
struct Planes { u32 width = 0, height = 0, h = 1, v = 1; bool grey = false; std::vector<u8> p[3]; u32 stride(int i) const { return i ? (width + h - 1) / h : width; } u32 rows(int i) const { return i ? (height + v - 1) / v : height; } }; // h, v: how many dots across and down share a colour
Planes read(const u8* d, size_t n);                       // throws Error
Planes smaller(const Planes& p, u32 shift);               // by 2, 4 or 8
void to_rgba(const Planes& p, u8* out, u32 stride);       // stride in dots
Planes from_rgba(const u8* in, u32 stride, u32 width, u32 height, bool blue_first, u32 h, u32 v);
Bytes write(const Planes& p, int squeeze);                // squeeze: 0 to 255, from the best to the smallest; 64 is about quality 85 as such things are usually counted
}
