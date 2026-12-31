// SPDX-License-Identifier: GPL-3.0-or-later
// Vita shaders as SPIR-V, for Vulkan.
#pragma once
#include "gxp.h"

namespace spirv {
// How the two sides of a draw meet:
//   vertex inputs      location = the attribute's place in the list given here
//   varyings           locations 0-1 colours, 2 fog, 3-12 texture coordinates
//   set 0, binding 0   the vertex program's default uniforms; binding 1, the fragment program's
//   set 0, binding 2+  fragment textures, by unit
//   set 0, after those: the two programs' memory, then vertex textures, by unit
//   set 0, PICTURE     what's already in the picture, for fragment programs that read it (an input attachment)
//   push constants     scale.xyzw, offset.xyzw, for turning clip space into Vulkan's
constexpr u32 VARYINGS = 13, TEXTURES = 16;
constexpr u32 VERTEX_MEMORY = 2 + TEXTURES, FRAGMENT_MEMORY = 3 + TEXTURES, VERTEX_TEXTURES = 4 + TEXTURES, PICTURE = 4 + 2 * TEXTURES, BINDINGS = PICTURE + 1; // where the programs find their uniform buffers
struct Attribute { u32 reg, components; bool half; bool integer, is_signed; bool raw = false; u32 bytes = 0; }; // raw: registers just as they are. bytes: goes in one register, as bytes, each first times this; // what arrives: floats, or whole numbers to convert

std::vector<u32> vertex(const gxp::Program& p, const std::vector<Attribute>& attributes);
enum Finish : u32 { Plain, Curved, Positive, Raw }; // what's done to colours before they're written: made sRGB, kept from being negative, or given as the bits that they are
std::vector<u32> fragment(const gxp::Program& p, u32 picture = 0, Finish finish = Plain); // picture: whether it can be read (1), and has several samples (2)
}
