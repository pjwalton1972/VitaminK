// SPDX-License-Identifier: GPL-3.0-or-later
// A compiled Vita shader. The layout was worked out from public shaders whose source is known.
#pragma once
#include "../common.h"
#include <map>

namespace gxp {
struct Parameter {
    std::string name;
    u32 category, type, components, container, semantic, semantic_index, array, resource;
    enum { Attribute, Uniform, Sampler, Auxiliary, UniformBuffer };
};
struct Container { u32 index, base, size; };        // a uniform buffer's place in the secondary attributes, in registers
struct Literal { u32 reg, value; };
// One thing the hardware prepares before a fragment program starts, in the primary attributes, in order.
struct Input {
    int varying = -1;                               // 0-9 texture coordinate, 10-11 colour, 12 fog, 13 the place in the picture, or none
    u32 varying_regs = 0; bool varying_half = false;
    int coord = -1; u32 unit = 0; bool cube = false, divided = false; // a texture read with this texture coordinate, or none (divided: by its last component, first)
    u32 texture_regs = 0;                           // 4: 32-bit floats; 2: 16-bit floats; 1: one 32-bit float
};
struct Program {
    static constexpr u32 DEFAULT_UNIFORMS = 14, LITERALS = 19, OWN_MEMORY = 18, NOWHERE = 0xFFFF; // the last: for a buffer whose contents, not address, are in registers
    bool fragment; u32 size, flags; Bytes raw;      // (as it was given)
    struct Blend { bool on = false; u8 func = 0, src = 0, dst = 0, alpha_src = 1; } blend; // what it did for itself at its end, where the hardware can do that instead. (The values are SceGxm's.)
    bool reads_colour = false;                      // it starts with what's already in the picture there, in the output registers
    std::vector<Parameter> parameters; std::vector<Container> containers; std::vector<Literal> literals; std::vector<Input> inputs;
    std::vector<u64> primary, secondary;
    std::map<u32, u32> samplers;                    // secondary attribute -> the texture unit whose description starts there
    struct Read { u32 unit; bool cube; }; std::vector<Read> reads; // textures that the code itself reads
    struct Result { u32 reg = 0, type = 1, components = 4; } result; // a fragment program's colour, in the primary attributes; types as in Parameter
    // Buffers that the code reads from memory itself, laid out one after another as it will see them. `reg` is the secondary attribute that
    // holds the address, less a little (`bias`); `at` is where we put it, in bytes. The first 16 bytes are kept as zeros, for reads that miss.
    struct Block { u32 index, reg; i32 bias; u32 at, size, sure = 0; }; std::vector<Block> blocks; u32 blocks_size = 16; // sure: how much of it there's bound to be, if not all
    std::vector<u8> textures_used, buffers_used;    // the numbers of those that it names, in order
    u32 pa_count, sa_count, default_uniforms;       // the last in registers
    u32 varyings_out, coords_out;                   // which outputs a vertex program has
    struct Out { int position, color[2], fog, coord[10], coord_n[10], psize; u32 total; } out{};
};
Program parse(const u8* data, size_t size);
}
