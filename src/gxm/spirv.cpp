// SPDX-License-Identifier: GPL-3.0-or-later
#include "spirv.h"
#include "usse.h"
#include <map>

namespace spirv {
using usse::Bank; using Words = std::vector<u32>;

enum Op : u16 {
    ExtInstImport = 11, ExtInst = 12, MemoryModel = 14, EntryPoint = 15, ExecutionMode = 16, Capability = 17, TypeVoid = 19, TypeBool = 20, TypeInt = 21, TypeFloat = 22, TypeVector = 23,
    TypeImage = 25, TypeSampledImage = 27, TypeArray = 28, TypeRuntimeArray = 29, TypeStruct = 30, TypePointer = 32, TypeFunction = 33, ConstantTrue = 41, Constant = 43, Function = 54, FunctionEnd = 56, Variable = 59,
    Load = 61, Store = 62, AccessChain = 65, Decorate = 71, MemberDecorate = 72, CompositeConstruct = 80, CompositeExtract = 81, SampleImplicit = 87, SampleExplicit = 88, Gather = 96, ImageRead = 98, ImageOf = 100, QuerySize = 103,
    ConvertFToU = 109, ConvertFToS = 110, ConvertSToF = 111, ConvertUToF = 112, Bitcast = 124, FNegate = 127, IAdd = 128, FAdd = 129, IMul = 132, FMul = 133, FDiv = 136, LogicalAnd = 167, LogicalNot = 168, Select = 169,
    IEqual = 170, INotEqual = 171, ULess = 176, SGreater = 173, SGreaterEqual = 175, SLess = 177, SLessEqual = 179, FEqual = 180, FUnordNotEqual = 183, FLess = 184, FGreater = 186, FLessEqual = 188, FGreaterEqual = 190,
    ShiftRight = 194, ShiftRightSigned = 195, ShiftLeft = 196, BitOr = 197, BitXor = 198, BitAnd = 199, DPdxCoarse = 213, DPdyCoarse = 214, LoopMerge = 246, SelectionMerge = 247, Label = 248, Branch = 249, BranchConditional = 250, Kill = 252, Return = 253,
};
enum Std : u32 { RoundEven = 2, FAbs = 4, Floor = 8, Fract = 10, Pow = 26, Exp2 = 29, Log2 = 30, InverseSqrt = 32, FMin = 37, FMax = 40, FClamp = 43, Fma = 50, PackHalf = 58, UnpackHalf = 62 };
enum Storage : u32 { UniformConstant = 0, Input = 1, Uniform = 2, Output = 3, Private = 6, PushConstant = 9 };

class Module final : public usse::Builder {
public:
    explicit Module(bool fragment) : fragment_(fragment) {
        glsl_ = id(); void_ = id(); emit(types_, TypeVoid, {void_}); bool_ = id(); emit(types_, TypeBool, {bool_});
        f32_ = id(); emit(types_, TypeFloat, {f32_, 32}); u32_ = id(); emit(types_, TypeInt, {u32_, 32, 0}); i32_ = id(); emit(types_, TypeInt, {i32_, 32, 1});
        vec2_ = id(); emit(types_, TypeVector, {vec2_, f32_, 2}); vec3_ = id(); emit(types_, TypeVector, {vec3_, f32_, 3}); vec4_ = id(); emit(types_, TypeVector, {vec4_, f32_, 4}); uvec4_ = id(); emit(types_, TypeVector, {uvec4_, u32_, 4});
        cur_ = &body_;
    }
    // ---- Building blocks
    u32 id() { return next_++; }
    static void emit(Words& w, Op op, std::initializer_list<u32> a) { w.push_back(u32(a.size() + 1) << 16 | op); w.insert(w.end(), a); }
    static void emit(Words& w, Op op, const Words& a) { w.push_back(u32(a.size() + 1) << 16 | op); w.insert(w.end(), a.begin(), a.end()); }
    static void text(Words& w, const char* s) { size_t n = std::strlen(s) / 4 + 1, at = w.size(); w.resize(at + n); std::memcpy(&w[at], s, std::strlen(s)); }
    u32 op(Op o, u32 type, std::initializer_list<u32> a) { u32 r = id(); Words w{type, r}; w.insert(w.end(), a); emit(*cur_, o, w); return r; }
    u32 std(Std f, u32 type, std::initializer_list<u32> a) { u32 r = id(); Words w{type, r, glsl_, u32(f)}; w.insert(w.end(), a); emit(*cur_, ExtInst, w); return r; }
    u32 pointer(Storage s, u32 type) { u32& p = pointers_[{s, type}]; if (!p) { p = id(); emit(types_, TypePointer, {p, u32(s), type}); } return p; }
    u32 variable(Storage s, u32 type) { u32 pt = pointer(s, type), v = id(); emit(types_, Variable, {pt, v, u32(s)}); if (s == Input || s == Output) interface_.push_back(v); return v; }
    u32 const_u(u32 v) { u32& c = uints_[v]; if (!c) { c = id(); emit(types_, Constant, {u32_, c, v}); } return c; }
    u32 const_f(u32 bits) { u32& c = floats_[bits]; if (!c) { c = id(); emit(types_, Constant, {f32_, c, bits}); } return c; }
    u32 const_f(float v) { u32 b; std::memcpy(&b, &v, 4); return const_f(b); }
    void decorate(u32 v, std::initializer_list<u32> a) { Words w{v}; w.insert(w.end(), a); emit(decorations_, Decorate, w); }
    u32 location(Storage s, u32 type, u32 n) { u32 v = variable(s, type); decorate(v, {30, n}); return v; }
    u32 load_var(u32 type, u32 v) { return op(Load, type, {v}); }
    void store_var(u32 v, u32 x) { emit(*cur_, Store, {v, x}); }
    u32 component(u32 vec, u32 i) { return op(CompositeExtract, f32_, {vec, i}); }
    u32 make4(u32 a, u32 b, u32 c, u32 d) { return op(CompositeConstruct, vec4_, {a, b, c, d}); }

    // ---- Uniforms: a block of uvec4
    u32 uniforms(u32 binding, u32 regs) {
        u32 arr = id(); emit(types_, TypeArray, {arr, uvec4_, const_u(std::max(1u, (regs + 3) / 4))}); decorate(arr, {6, 16});
        u32 st = id(); emit(types_, TypeStruct, {st, arr}); decorate(st, {2}); emit(decorations_, MemberDecorate, {st, 0, 35, 0});
        u32 v = variable(Uniform, st); decorate(v, {34, 0}); decorate(v, {33, binding}); return v;
    }
    u32 uniform_word(u32 block, u32 n) { return load_var(u32_, op(AccessChain, pointer(Uniform, u32_), {block, const_u(0), const_u(n / 4), const_u(n & 3)})); }

    // ---- Registers live in variables, one each, made when first mentioned
    u32 reg(Bank b, u32 n) { u32& v = regs_[{b, n}]; if (!v) v = variable(Private, u32_); return v; }
    const std::map<std::pair<Bank, u32>, u32>& regs() const { return regs_; }
    u32 load(Bank b, u32 n) override { return load_var(u32_, reg(b, n)); }
    void store(Bank b, u32 n, u32 x) override { store_var(reg(b, n), x); }
    // The registers that programs step through are lists of uniforms, so those are read from the uniforms themselves.
    u32 load_from(Bank b, u32 n, u32 more) override {
        // (`n` needn't be in the list itself: where it starts can be part of the index.)
        for (auto& c : program->containers) if (b == Bank::SA && c.index == gxp::Program::DEFAULT_UNIFORMS && c.size) {
            u32 i = op(IAdd, u32_, {more, const_u(n - c.base)}); i = op(Select, u32_, {op(ULess, bool_, {i, const_u(c.size)}), i, const_u(c.size - 1)});
            return load_var(u32_, op(AccessChain, pointer(Uniform, u32_), {uniform_block(), const_u(0), op(ShiftRight, u32_, {i, const_u(2)}), op(BitAnd, u32_, {i, const_u(3)})}));
        }
        throw Error("a shader that picks from a list of registers isn't handled yet");
    }
    u32 uniform_block() { if (!block_) { u32 size = 0; for (auto& c : program->containers) if (c.index == gxp::Program::DEFAULT_UNIFORMS) size = c.size; block_ = uniforms(fragment_ ? 1 : 0, std::max(program->default_uniforms, size)); } return block_; }
    const gxp::Program* program = nullptr;
    u32 front_facing() override { if (!facing_) { facing_ = variable(Input, bool_); decorate(facing_, {11, 17}); } return op(Select, u32_, {load_var(bool_, facing_), const_u(1), const_u(0)}); }
    u32 pred(u32 n) { u32& v = preds_[n]; if (!v) v = variable(Private, bool_); return v; }
    u32 load_pred(u32 n) override { return load_var(bool_, pred(n)); }
    void store_pred(u32 n, u32 x) override { store_var(pred(n), x); }

    // ---- What instructions are made of
    u32 constant(u32 b) override { return const_u(b); }
    u32 as_float(u32 x) override { return op(Bitcast, f32_, {x}); }
    u32 as_bits(u32 x) override { return op(Bitcast, u32_, {x}); }
    u32 half(u32 x, u32 w) override { return component(std(UnpackHalf, vec2_, {x}), w); }
    u32 halves(u32 l, u32 h) override { return std(PackHalf, u32_, {op(CompositeConstruct, vec2_, {l, h})}); }
    u32 f1(F1 f, u32 a) override {
        switch (f) {
        case F1::Neg: return op(FNegate, f32_, {a}); case F1::Abs: return std(FAbs, f32_, {a}); case F1::Fract: return std(Fract, f32_, {a}); case F1::Rcp: return op(FDiv, f32_, {const_f(1.f), a});
        case F1::Rsq: return std(InverseSqrt, f32_, {a}); case F1::Log2: return std(Log2, f32_, {a}); case F1::Exp2: return std(Exp2, f32_, {a}); case F1::Floor: return std(Floor, f32_, {a}); case F1::Round: return std(RoundEven, f32_, {a});
        case F1::Dx: rough_ = true; return op(DPdxCoarse, f32_, {a}); default: rough_ = true; return op(DPdyCoarse, f32_, {a}); // one answer for each four pixels, as the Vita has it
        }
    }
    u32 f2(F2 f, u32 a, u32 b) override { return f == F2::Add ? op(FAdd, f32_, {a, b}) : f == F2::Mul ? op(FMul, f32_, {a, b}) : std(f == F2::Min ? FMin : FMax, f32_, {a, b}); }
    u32 mad(u32 a, u32 b, u32 c) override { return op(FAdd, f32_, {op(FMul, f32_, {a, b}), c}); }
    u32 compare(Cmp c, u32 a, u32 b) override { static const Op o[] = {FLess, FLessEqual, FEqual, FUnordNotEqual, FGreater, FGreaterEqual}; return op(o[int(c)], bool_, {a, b}); }
    u32 compare_int(Cmp c, u32 a, u32 b) override { static const Op o[] = {SLess, SLessEqual, IEqual, INotEqual, SGreater, SGreaterEqual}; return op(o[int(c)], bool_, {a, b}); }
    u32 u2(U2 f, u32 a, u32 b) override { static const Op o[] = {IMul, IAdd, BitAnd, BitOr, BitXor, ShiftLeft, ShiftRight, ShiftRightSigned}; return op(o[int(f)], u32_, {a, b}); }
    u32 to_int(u32 a, bool s) override { return s ? op(Bitcast, u32_, {op(ConvertFToS, i32_, {a})}) : op(ConvertFToU, u32_, {a}); }
    u32 from_int(u32 a, bool s) override { return op(s ? ConvertSToF : ConvertUToF, f32_, {a}); }
    u32 logic_not(u32 a) override { return op(LogicalNot, bool_, {a}); }
    u32 logic_and(u32 a, u32 b) override { return op(LogicalAnd, bool_, {a, b}); }
    u32 select(u32 c, u32 a, u32 b) override { u32 t = u32_; if (is_float(a)) t = f32_; return op(Select, t, {c, a, b}); }
    void sample(const Look& l, u32* rgba) override {
        auto join = [&](const u32* c) { return l.cube ? op(CompositeConstruct, vec3_, {c[0], c[1], c[2]}) : op(CompositeConstruct, vec2_, {c[0], c[1]}); };
        u32 at = join(l.at), r;
        if (l.how == Look::Slopes) { u32 dx = join(l.extra), dy = join(l.extra + (l.cube ? 3 : 2)), t = picture(l.unit, l.cube); r = op(SampleExplicit, vec4_, {t, at, 4, dx, dy}); }
        else if (l.how == Look::Level || !fragment_) { u32 level = l.how == Look::Plain ? const_f(0.f) : l.extra[0], t = picture(l.unit, l.cube); r = op(SampleExplicit, vec4_, {t, at, 2, level}); } // (only pixels have neighbours to reckon a level from)
        else if (l.how == Look::Bias) { u32 t = picture(l.unit, l.cube); r = op(SampleImplicit, vec4_, {t, at, 1, l.extra[0]}); }
        else r = texture(l.unit, l.cube, at);
        for (u32 i = 0; i < 4; i++) rgba[i] = component(r, i);
    }
    void corners(const Look& l, u32* dots, u32* shares) override {
        asks_ = true; u32 at = op(CompositeConstruct, vec2_, {l.at[0], l.at[1]}), t = picture(l.unit, false), all = op(Gather, vec4_, {t, at, const_u(0)}), size = op(QuerySize, uvec2(), {op(ImageOf, image_ids_[0], {t}), const_u(0)});
        static const u32 WHERE[4] = {3, 2, 0, 1}; for (u32 i = 0; i < 4; i++) dots[i] = component(all, WHERE[i]);
        u32 part[2], rest[2]; for (u32 i = 0; i < 2; i++) {
            u32 n = op(ConvertUToF, f32_, {op(CompositeExtract, u32_, {size, i})}); part[i] = op(FMul, f32_, {std(Floor, f32_, {op(FMul, f32_, {std(Fract, f32_, {op(FAdd, f32_, {op(FMul, f32_, {l.at[i], n}), const_f(-.5f)})}), const_f(32.f)})}), const_f(1.f / 32)}); /* the Vita only goes in steps, of a 16th to a 64th */ rest[i] = op(FAdd, f32_, {const_f(1.f), op(FNegate, f32_, {part[i]})}); }
        for (u32 i = 0; i < 4; i++) shares[i] = op(FMul, f32_, {i & 1 ? part[0] : rest[0], i & 2 ? part[1] : rest[1]});
    }
    u32 uvec2() { if (!uvec2_) { uvec2_ = id(); emit(types_, TypeVector, {uvec2_, u32_, 2}); } return uvec2_; }
    u32 uvec2_ = 0, image_ids_[2]{}; bool asks_ = false;
    u32 texture(u32 unit, bool cube, u32 coords) { return op(SampleImplicit, vec4_, {picture(unit, cube), coords}); }
    u32 picture(u32 unit, bool cube) {
        u32& v = textures_[unit];
        if (!v) {
            u32& si = image_types_[cube];         // one type for each shape, however many textures
            if (!si) { u32 im = id(); image_ids_[cube] = im; emit(types_, TypeImage, {im, f32_, cube ? 3u : 1u, 0, 0, 0, 1, 0}); si = id(); emit(types_, TypeSampledImage, {si, im}); }
            v = variable(UniformConstant, si); decorate(v, {34, 0}); decorate(v, {33, (fragment_ ? 2 : VERTEX_TEXTURES) + unit}); sampled_[unit] = si;
        }
        return load_var(sampled_[unit], v);
    }
    u32 behind(bool many) { // what's already in the picture (with several samples, in the one that this is for, which has the program run for each)
        u32 im = id(); emit(types_, TypeImage, {im, f32_, 6, 0, 0, many, 2, 0}); u32 v = variable(UniformConstant, im); decorate(v, {34, 0}); decorate(v, {33, PICTURE}); decorate(v, {43, 0}); behind_ = true;
        u32 at = id(); emit(types_, TypeVector, {at, i32_, 2}); 
        const u32 here = op(Bitcast, at, {op(CompositeConstruct, uvec2(), {const_u(0), const_u(0)})}); if (!many) return op(ImageRead, vec4_, {load_var(im, v), here});
        u32 which = variable(Input, i32_); decorate(which, {11, 18}); decorate(which, {14}); each_ = true; return op(ImageRead, vec4_, {load_var(im, v), here, 0x40, load_var(i32_, which)});
    }
    bool behind_ = false, each_ = false;
    void kill(u32 c) override {
        if (!c) { if (!true_) { true_ = id(); emit(types_, ConstantTrue, {bool_, true_}); } c = true_; }
        u32 yes = id(), on = id();
        emit(*cur_, SelectionMerge, {on, 0}); emit(*cur_, BranchConditional, {c, yes, on}); emit(*cur_, Label, {yes}); emit(*cur_, Kill, Words{}); emit(*cur_, Label, {on});
    }

    void depth(u32 v) override { if (!depth_) { depth_ = variable(Output, f32_); decorate(depth_, {11, 22}); } store_var(depth_, v); }

    // The program's memory: a read-only list of words. The first is always zero, and stands for anywhere outside it.
    u32 memory(u32 a) override {
        if (!memory_) {
            u32 arr = id(); emit(types_, TypeRuntimeArray, {arr, u32_}); decorate(arr, {6, 4}); u32 st = id(); emit(types_, TypeStruct, {st, arr}); decorate(st, {3}); emit(decorations_, MemberDecorate, {st, 0, 35, 0}); emit(decorations_, MemberDecorate, {st, 0, 24});
            memory_ = variable(Uniform, st); decorate(memory_, {34, 0}); decorate(memory_, {33, fragment_ ? FRAGMENT_MEMORY : VERTEX_MEMORY});
        }
        u32 n = op(ShiftRight, u32_, {a, const_u(2)}); n = op(Select, u32_, {op(ULess, bool_, {n, const_u(memory_size / 4)}), n, const_u(0)});
        return load_var(u32_, op(AccessChain, pointer(Uniform, u32_), {memory_, const_u(0), n}));
    }
    u32 memory_size = 0;
    u32 own_ = 0;
    u32 own_at(u32 n) {
        if (!own_) { u32 arr = id(); emit(types_, TypeArray, {arr, u32_, const_u(OWN)}); own_ = variable(Private, arr); }
        return op(AccessChain, pointer(Private, u32_), {own_, op(BitAnd, u32_, {n, const_u(OWN - 1)})});
    }
    u32 own(u32 n) override { return load_var(u32_, own_at(n)); }
    void own(u32 n, u32 x) override { u32 at = own_at(n); store_var(at, x); }
    // Loops, with a limit: a graphics chip that never finishes takes the whole app with it.
    void loop_begin() override {
        Loop l{id(), id(), id(), variable(Private, u32_)}; u32 body = id(); store_var(l.count, const_u(0));
        emit(*cur_, Branch, {l.head}); emit(*cur_, Label, {l.head}); emit(*cur_, LoopMerge, {l.out, l.more, 0}); emit(*cur_, Branch, {body}); emit(*cur_, Label, {body}); loops_.push_back(l);
    }
    bool loop_end(u32 again) override {
        Loop l = loops_.back(); loops_.pop_back(); emit(*cur_, Branch, {l.more}); emit(*cur_, Label, {l.more});
        u32 n = op(IAdd, u32_, {load_var(u32_, l.count), const_u(1)}); store_var(l.count, n); u32 c = op(LogicalAnd, bool_, {again, op(ULess, bool_, {n, const_u(65536)})});
        emit(*cur_, BranchConditional, {c, l.head, l.out}); emit(*cur_, Label, {l.out}); return false;
    }

    void in_prologue() { cur_ = &prologue_; }
    void in_body() { cur_ = &body_; }
    Words finish() {
        u32 fn = id(), ft = id(), start = id(); emit(types_, TypeFunction, {ft, void_});
        Words w{0x07230203, 0x00010000, 0, 0, 0};
        emit(w, Capability, {1}); if (rough_) emit(w, Capability, {51}); if (asks_) emit(w, Capability, {50}); if (behind_) emit(w, Capability, {40}); if (each_) emit(w, Capability, {35});
        { Words a{glsl_}; text(a, "GLSL.std.450"); emit(w, ExtInstImport, a); }
        emit(w, MemoryModel, {0, 1});
        { Words a{fragment_ ? 4u : 0u, fn}; text(a, "main"); a.insert(a.end(), interface_.begin(), interface_.end()); emit(w, EntryPoint, a); }
        if (fragment_) emit(w, ExecutionMode, {fn, 7}); if (depth_) emit(w, ExecutionMode, {fn, 12});
        for (auto* part : {&decorations_, &types_}) w.insert(w.end(), part->begin(), part->end());
        emit(w, Function, {void_, fn, 0, ft}); emit(w, Label, {start});
        w.insert(w.end(), prologue_.begin(), prologue_.end()); w.insert(w.end(), body_.begin(), body_.end());
        emit(w, Return, Words{}); emit(w, FunctionEnd, Words{});
        w[3] = next_; return w;
    }
    u32 f32_, u32_, i32_, bool_, vec2_, vec3_, vec4_, uvec4_, void_;
    Words types_, decorations_;
private:
    u32 depth_ = 0;
    // Floats and raw bits are kept apart by SPIR-V, so select has to know which it was given.
    bool is_float(u32 v) {
        for (size_t i = scanned_[cur_ == &body_]; i < cur_->size();) { u32 h = (*cur_)[i], n = h >> 16, o = h & 0xFFFF; if (n >= 3 && o != Store && o != EntryPoint && o < 246) kinds_[(*cur_)[i + 2]] = (*cur_)[i + 1]; i += n; scanned_[cur_ == &body_] = i; }
        auto it = kinds_.find(v); if (it != kinds_.end()) return it->second == f32_;
        for (auto& [b, c] : floats_) if (c == v) return true;
        return false;
    }
    bool rough_ = false; u32 block_ = 0, facing_ = 0; struct Loop { u32 head, more, out, count; }; std::vector<Loop> loops_;
    bool fragment_; u32 memory_ = 0, next_ = 1, glsl_, true_ = 0; Words prologue_, body_, *cur_; std::vector<u32> interface_;
    std::map<std::pair<u32, u32>, u32> pointers_; std::map<u32, u32> uints_, floats_, textures_, sampled_, kinds_; std::map<std::pair<Bank, u32>, u32> regs_; std::map<u32, u32> preds_; u32 image_types_[2]{}; size_t scanned_[2]{};
};

// Uniforms and literals, for the registers that the program turned out to use.
static void fill_uniforms(Module& m, const gxp::Program& p) {
    u32 zero = m.const_u(0);
    auto used = m.regs();
    for (auto& [k, var] : used) {
        if (k.first != Bank::SA) { if (k.first != Bank::PA || !p.fragment) m.store_var(var, zero); continue; }
        u32 value = zero;
        for (auto& c : p.containers) {
            if (k.second < c.base || k.second >= c.base + c.size) continue;
            if (c.index == gxp::Program::DEFAULT_UNIFORMS) value = m.uniform_word(m.uniform_block(), k.second - c.base);
            else if (c.index < gxp::Program::DEFAULT_UNIFORMS) { for (auto& b : p.blocks) if (b.index == c.index && b.reg == gxp::Program::NOWHERE) value = m.memory(m.const_u(b.at + (k.second - c.base) * 4)); }
            else if (c.index == gxp::Program::LITERALS) { for (auto& b : p.blocks) if (b.reg == k.second) value = m.const_u(b.at + u32(b.bias)); for (auto& l : p.literals) if (c.base + l.reg == k.second) value = m.const_u(l.value); }
        }
        m.store_var(var, value);
    }
}
static void carry_out(Module& m, const gxp::Program& p) { m.program = &p; m.memory_size = p.blocks_size; usse::translate(p, true, m); usse::translate(p, false, m); }

std::vector<u32> vertex(const gxp::Program& p, const std::vector<Attribute>& attributes) {
    if (p.fragment) throw Error("a fragment program where a vertex program should be");
    Module m(false);
    carry_out(m, p);
    // The end: position and varyings
    u32 pc = m.id(); Module::emit(m.types_, TypeStruct, {pc, m.vec4_, m.vec4_}); m.decorate(pc, {2});
    Module::emit(m.decorations_, MemberDecorate, {pc, 0, 35, 0}); Module::emit(m.decorations_, MemberDecorate, {pc, 1, 35, 16});
    u32 push = m.variable(PushConstant, pc);
    auto constant = [&](u32 i) { return m.load_var(m.vec4_, m.op(AccessChain, m.pointer(PushConstant, m.vec4_), {push, m.const_u(i)})); };
    u32 scale = constant(0), offset = constant(1);
    u32 pos_out = m.variable(Output, m.vec4_), size_out = m.variable(Output, m.f32_); m.decorate(pos_out, {11, 0}); m.decorate(size_out, {11, 1});
    auto out = [&](int at, u32 c) { return m.as_float(m.load(Bank::O, u32(at) + c)); };
    u32 w = out(0, 3), v[3]; // window = offset + scale * position / w, kept in clip space
    for (u32 c = 0; c < 3; c++) v[c] = m.op(FAdd, m.f32_, {m.op(FMul, m.f32_, {out(0, c), m.component(scale, c)}), m.op(FMul, m.f32_, {w, m.component(offset, c)})});
    m.store_var(pos_out, m.make4(v[0], v[1], v[2], w));
    m.store_var(size_out, p.out.psize >= 0 ? out(p.out.psize, 0) : m.const_f(1.f));
    u32 zero = m.const_f(0.f), one = m.const_f(1.f);
    for (u32 l = 0; l < VARYINGS; l++) {
        int at = l < 2 ? p.out.color[l] : l == 2 ? p.out.fog : p.out.coord[l - 3], n = l < 2 ? 4 : l == 2 ? 1 : p.out.coord_n[l - 3];
        u32 c[4]; for (int i = 0; i < 4; i++) c[i] = at >= 0 && i < n ? out(at, u32(i)) : i == 3 ? (at >= 0 && n == 3 ? c[2] : one) : zero; // (the last of three is repeated, for those that divide by it)
        if (l < 2 && at >= 0) for (u32& x : c) x = m.std(FClamp, m.f32_, {x, zero, one}); // colours are kept between 0 and 1 on the way (Mind Zero's figures are far too bright otherwise)
        m.store_var(m.location(Output, m.vec4_, l), m.make4(c[0], c[1], c[2], c[3]));
    }
    // The beginning, now that it's known which registers matter
    m.in_prologue();
    fill_uniforms(m, p);
    auto used = m.regs(); u32 ivec4 = 0;
    if (p.flags & 0x20000) { // wants the vertex's number, which comes after what's read for it. (Seen only where there's nothing else, which is how Odin Sphere copies pictures)
        u32 at = 0; for (const Attribute& x : attributes) at = std::max(at, x.reg + std::max(1u, x.components)); u32 v = m.variable(Input, m.i32_); m.decorate(v, {11, 42}); if (used.count({Bank::PA, at})) m.store(Bank::PA, at, m.op(Bitcast, m.u32_, {m.load_var(m.i32_, v)}));
    }
    for (u32 i = 0; i < attributes.size(); i++) {
        const Attribute& a = attributes[i]; u32 type = m.vec4_, comp = m.f32_;
        if (a.raw) { comp = m.u32_; type = m.uvec4_; }
        if (a.integer) { comp = a.is_signed ? m.i32_ : m.u32_; if (a.is_signed && !ivec4) { ivec4 = m.id(); Module::emit(m.types_, TypeVector, {ivec4, comp, 4}); } type = a.is_signed ? ivec4 : m.uvec4_; }
        u32 all = 0, c[4];
        for (u32 k = 0; k < 4; k++) {
            c[k] = k == 3 ? one : zero;
            if (k >= a.components) continue;
            if (!all) all = m.load_var(type, m.location(Input, type, i));
            c[k] = m.op(CompositeExtract, comp, {all, k});
            if (a.integer) c[k] = m.op(a.is_signed ? ConvertSToF : ConvertUToF, m.f32_, {c[k]});
        }
        if (a.raw) { for (u32 k = 0; k < a.components; k++) if (used.count({Bank::PA, a.reg + k})) m.store(Bank::PA, a.reg + k, c[k]); continue; }
        if (a.bytes) { using U2 = usse::Builder::U2; u32 v = m.const_u(0); // rounded to the nearest, either side of nothing
            for (u32 k = 0; k < a.components; k++) v = m.u2(U2::Or, v, m.u2(U2::Shl, m.u2(U2::And, m.to_int(m.f1(usse::Builder::F1::Round, m.op(FMul, m.f32_, {c[k], m.const_f(float(a.bytes))})), true), m.const_u(255)), m.const_u(k * 8)));
            if (used.count({Bank::PA, a.reg})) m.store(Bank::PA, a.reg, v); continue; }
        for (u32 k = 0; k < (a.half ? 2u : 4u); k++) if (used.count({Bank::PA, a.reg + k})) m.store(Bank::PA, a.reg + k, a.half ? m.halves(c[k * 2], c[k * 2 + 1]) : m.as_bits(c[k]));
    }
    return m.finish();
}

std::vector<u32> fragment(const gxp::Program& p, u32 picture, Finish finish) {
    if (!p.fragment) throw Error("a vertex program where a fragment program should be");
    Module m(true);
    carry_out(m, p);
    u32 out = m.location(Output, finish == Raw ? m.uvec4_ : m.vec4_, 0), c[4], zero = m.const_f(0.f), one = m.const_f(1.f);
    const Bank from = p.reads_colour || m.regs().count({Bank::O, p.result.reg}) ? Bank::O : Bank::PA; // those that blend for themselves leave it where they found what was there, and those that make it just as the picture keeps it leave it there too
    for (u32 i = 0; i < 4; i++) {
        c[i] = i == 3 ? one : zero;
        if (i >= p.result.components) continue;
        switch (p.result.type) {
        case 0: c[i] = m.as_float(m.load(from, p.result.reg + i)); break;
        case 1: c[i] = m.half(m.load(from, p.result.reg + i / 2), i & 1); break;
        case 7: c[i] = m.op(FMul, m.f32_, {m.from_int(m.u2(usse::Builder::U2::And, m.u2(usse::Builder::U2::Shr, m.load(from, p.result.reg), m.const_u(i * 8)), m.const_u(255)), false), m.const_f(1.f / 255)}); break;
        case 3: case 4: c[i] = m.as_float(m.load(from, p.result.reg + i)); break; // bits for the surface to keep just as they are
        default: throw Error(fmt("a shader that gives its colour as type %u isn't handled yet", p.result.type));
        }
    }
    if (finish == Positive) for (u32 i = 0; i < 4; i++) c[i] = m.f2(usse::Builder::F2::Min, m.f2(usse::Builder::F2::Max, c[i], zero), m.const_f(i == 3 ? 1.f : 64512.f));
    if (finish == Curved && p.result.type != 3 && p.result.type != 4) for (u32 i = 0; i < 3; i++) {
        using F2 = usse::Builder::F2; u32 v = m.f2(F2::Min, m.f2(F2::Max, c[i], zero), one), high = m.f2(F2::Add, m.f2(F2::Mul, m.std(Pow, m.f32_, {v, m.const_f(1 / 2.4f)}), m.const_f(1.055f)), m.const_f(-0.055f));
        c[i] = m.op(Select, m.f32_, {m.compare(usse::Builder::Cmp::Lt, v, m.const_f(0.0031308f)), m.f2(F2::Mul, v, m.const_f(12.92f)), high});
    }
    if (finish == Raw) m.store_var(out, m.op(CompositeConstruct, m.uvec4_, {m.as_bits(c[0]), m.as_bits(c[1]), m.as_bits(c[2]), m.as_bits(c[3])}));
    else m.store_var(out, m.make4(c[0], c[1], c[2], c[3]));

    m.in_prologue();
    fill_uniforms(m, p);
    auto used = m.regs(); u32 in[VARYINGS]{}, at = 0;
    for (auto& [k, var] : used) if (k.first == Bank::PA) m.store_var(var, m.const_u(0));
    if (p.reads_colour && picture) { // laid out as the program gives its own
        const u32 was = m.behind(picture > 1); auto put = [&](u32 n, u32 v) { if (used.count({Bank::O, n})) m.store(Bank::O, n, v); };
        for (u32 i = 0; i < 4; i++) if (p.result.type == 0) put(i, m.as_bits(m.component(was, i))); else if (i < 2 && p.result.type == 1) put(i, m.halves(m.component(was, i * 2), m.component(was, i * 2 + 1)));
        if (p.result.type == 7) { using U2 = usse::Builder::U2; u32 all = m.const_u(0);
            for (u32 i = 0; i < 4; i++) all = m.u2(U2::Or, all, m.u2(U2::Shl, m.to_int(m.f2(usse::Builder::F2::Add, m.op(FMul, m.f32_, {m.component(was, i), m.const_f(255.f)}), m.const_f(0.5f)), false), m.const_u(i * 8)));
            put(0, all); }
    }
    u32 where = 0;
    auto varying = [&](int v) {
        if (v == 13) { if (!where) { u32 i = m.variable(Input, m.vec4_); m.decorate(i, {11, 15}); where = m.load_var(m.vec4_, i); } return where; } // this pixel's place in the picture, its depth, and 1 / w
        u32 l = v >= 10 ? u32(v - 10) : u32(v) + 3; if (l >= VARYINGS) throw Error("an unknown varying"); if (!in[l]) in[l] = m.load_var(m.vec4_, m.location(Input, m.vec4_, l)); return in[l]; };
    for (auto& i : p.inputs) {
        auto place = [&](u32 v, u32 regs, bool half) {
            for (u32 k = 0; k < regs; k++) if (used.count({Bank::PA, at + k})) m.store(Bank::PA, at + k, half ? m.halves(m.component(v, k * 2), m.component(v, k * 2 + 1)) : m.as_bits(m.component(v, k)));
            at += regs; };
        if (i.varying >= 0) place(varying(i.varying), i.varying_regs, i.varying_half);
        if (i.coord >= 0) {
            u32 v = varying(i.coord), x = m.component(v, 0), y = m.component(v, 1);
            if (i.divided) { u32 w = m.component(v, 3); x = m.op(FDiv, m.f32_, {x, w}); y = m.op(FDiv, m.f32_, {y, w}); }
            u32 t = m.texture(i.unit, i.cube, i.cube ? m.op(CompositeConstruct, m.vec3_, {x, y, m.component(v, 2)}) : m.op(CompositeConstruct, m.vec2_, {x, y}));
            place(t, i.texture_regs, i.texture_regs == 2); // (in one register: a plain number, such as a depth)
        }
    }
    return m.finish();
}
}
