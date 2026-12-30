// SPDX-License-Identifier: GPL-3.0-or-later
// Reads the Vita's shader instructions (USSE2, for the SGX543) and carries them out
// through a Builder: one makes SPIR-V, another works with plain numbers, for tests.
#pragma once
#include "gxp.h"

namespace usse {
enum class Bank : u8 { R, O, PA, SA, I, Const, Imm, Index, Special }; // I: the internal registers, four floats each; Index: two that say which register to read
using V = u32;                                          // a value the builder knows by number

struct Builder {
    virtual ~Builder() = default;
    // Registers are 32 raw bits.
    virtual V load(Bank b, u32 n) = 0;
    virtual void store(Bank b, u32 n, V bits) = 0;
    virtual V load_from(Bank b, u32 n, V more) = 0;      // register n + more
    virtual V front_facing() = 0;                       // 1 or 0, as raw bits
    virtual V load_pred(u32 n) = 0;
    virtual void store_pred(u32 n, V b) = 0;
    virtual V constant(u32 bits) = 0;                   // raw bits
    virtual V as_float(V bits) = 0;
    virtual V as_bits(V f) = 0;
    virtual V half(V bits, u32 which) = 0;              // to a 32-bit float
    virtual V halves(V lo, V hi) = 0;                   // to raw bits
    enum class F1 { Neg, Abs, Fract, Rcp, Rsq, Log2, Exp2, Floor, Round, Dx, Dy };
    enum class F2 { Add, Mul, Min, Max };
    enum class Cmp { Lt, Le, Eq, Ne, Gt, Ge };
    enum class U2 { Mul, Add, And, Or, Xor, Shl, Shr, Asr };
    virtual V f1(F1 op, V a) = 0;
    virtual V f2(F2 op, V a, V b) = 0;
    virtual V mad(V a, V b, V c) = 0;
    virtual V compare(Cmp op, V a, V b) = 0;
    virtual V compare_int(Cmp op, V a, V b) = 0;        // signed, on raw bits
    virtual V u2(U2 op, V a, V b) = 0;
    virtual V to_int(V f, bool is_signed) = 0;          // rounds toward zero
    virtual V from_int(V bits, bool is_signed) = 0;
    virtual V logic_not(V b) = 0;
    virtual V logic_and(V a, V b) = 0;
    virtual V select(V cond, V a, V b) = 0;             // raw bits or floats, both alike
    // Reading a texture. `extra` is how much to add to the level of detail (Bias), the level itself (Level), or how fast the
    // coordinates change across and then down the screen (Slopes: two of each, or three for a cube). All floats.
    struct Look { u32 unit; bool cube; enum How { Plain, Bias, Level, Slopes } how; V at[3], extra[6]; };
    virtual void sample(const Look& l, V* rgba) = 0;
    // The four dots around a place in a flat texture, as they are (their first channel), and how much each counts when they're blended.
    // Programs that do their own comparing use this, for shadows.
    virtual void corners(const Look& l, V* dots, V* shares) = 0;
    virtual V memory(V address) = 0;                    // 32 bits, from the program's blocks (see gxp::Program::blocks)
    static constexpr u32 OWN = 256;                     // words of memory that each vertex or pixel has to itself
    virtual V own(V n) = 0;
    virtual void own(V n, V bits) = 0;
    virtual void loop_begin() = 0;                      // everything from here to loop_end happens again while its condition holds
    virtual bool loop_end(V again) = 0;                 // whether the caller should go back itself (the builder can't)
    virtual void kill(V cond) = 0;                      // 0 means always
    virtual void depth(V) {}                            // this pixel's, in place of its own
};

// Carries out one list of instructions. Throws Error, naming the instruction, if it meets one it doesn't know.
void translate(const gxp::Program& p, bool secondary, Builder& b);
}
