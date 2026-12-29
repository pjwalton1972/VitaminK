// SPDX-License-Identifier: GPL-3.0-or-later
// Sony's older fonts (.pgf): a small picture of each letter, 16 shades of grey, packed bit by bit.
#pragma once
#include "common.h"
#include <memory>

class Pgf {
public:
    struct Glyph { u32 w = 0, h = 0; i32 left = 0, top = 0, m[10]{}; u64 pixels = 0; bool rows = true, parts = false; }; // m: as SceFontCharInfo has them, in 1/64ths; pixels: in bits
    explicit Pgf(std::shared_ptr<Bytes> file);           // throws if it isn't one
    bool glyph(u32 c, Glyph& g) const;                   // false if there's no such letter
    using Dot = std::function<void(i32 x, i32 y, u8 v)>; void draw(const Glyph& g, const Dot& dot, bool whole = true) const; // from its top left, a little beyond its size at times; v: w * h, 0 to 15
    std::string name, style; float h = 0, v = 0, hres = 0, vres = 0; i32 most[10]{}; u16 most_w = 0, most_h = 0; u32 count = 0, shadows = 0; // `most`: as SceFontInfo has them
private:
    u32 bits(u64 at, u32 n) const;                       // zeros past the end
    std::shared_ptr<Bytes> b_; std::vector<std::array<i32, 2>> table_[4]; std::vector<std::array<u16, 2>> ranges_; u64 map_ = 0, where_ = 0, data_ = 0; u32 chars_ = 0, map_bits_ = 0, where_bits_ = 0, first_ = 0;
};
