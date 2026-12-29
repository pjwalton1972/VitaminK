// SPDX-License-Identifier: GPL-3.0-or-later
// Runs public shaders on random inputs and compares each with its source, written out again here.
// The programs are from VitaGXM (MIT, hypnomalice) and SDL (zlib): see THIRD_PARTY.md.
#include "numbers.h"
#include "formats.h"
#include "gxm/spirv.h"
#include <algorithm>
#include <filesystem>
#include <random>

using usse::Bank; using vec = std::array<float, 4>;
struct Run {                                    // what a shader is given, by name, and what it makes
    std::map<std::string, std::vector<float>> uniform, attribute; vec varying[12]{};
    vec position{}, color{}, coord[10]{}, out{}; float psize = 0; bool killed = false;
    vec u(const char* n, int row = 0) const { auto& x = uniform.at(n); return {x[row * 4], x[row * 4 + 1], x[row * 4 + 2], x[row * 4 + 3]}; }
    vec a(const char* n) const { auto& x = attribute.at(n); return {x[0], x[1], x[2], x[3]}; }
};
static void fake_texture(u32 unit, const float* c, float* rgba) { // smooth, and different for each unit
    for (int i = 0; i < 4; i++) rgba[i] = .5f + .45f * std::sin(c[0] * float(3 + i) + c[1] * float(5 - i) + float(unit) * 1.7f + float(i));
}
static vec tex(vec c, u32 unit = 0) { vec r; fake_texture(unit, c.data(), r.data()); return r; }

static void execute(const gxp::Program& p, Run& r, std::mt19937& rng, bool half_colour_out) {
    std::uniform_real_distribution<float> any(-2, 2), unit(0, 1); Numbers n; n.texture = fake_texture;
    for (auto& q : p.parameters) {
        if (q.category == gxp::Parameter::Sampler || q.category == gxp::Parameter::UniformBuffer) continue;
        auto& x = (q.category == gxp::Parameter::Attribute ? r.attribute : r.uniform)[q.name]; x.resize(std::max(4u, q.array * 4));
        for (auto& f : x) f = any(rng);
        if (q.name == "a_bones") for (auto& f : x) f = float(rng() % 32) + .3f;
        if (q.category == gxp::Parameter::Uniform && q.container != gxp::Program::DEFAULT_UNIFORMS) { // it's in a buffer
            n.blocks.resize(p.blocks_size); for (auto& k : p.blocks) if (k.index == q.container) { std::memcpy(&n.blocks.at(k.at + q.resource * 4 + x.size() * 4 - 1) - (x.size() * 4 - 1), x.data(), x.size() * 4); n.regs[Numbers::key(Bank::SA, k.reg)] = k.at + u32(k.bias); }
            continue; }
        if (q.category == gxp::Parameter::Attribute) { for (u32 c = 0; c < q.components; c++) n.reg(Bank::PA, q.resource + c, x[c]); }
        else for (u32 k = 0; k < q.array * q.components; k++) n.reg(Bank::SA, q.resource + k, x[k]);
    }
    for (auto& c : p.containers) if (c.index == gxp::Program::LITERALS) for (auto& l : p.literals) n.regs[Numbers::key(Bank::SA, c.base + l.reg)] = l.value;
    for (int i = 0; i < 12; i++) for (auto& f : r.varying[i]) f = i >= 10 ? unit(rng) : any(rng);
    u32 at = 0;
    for (auto& in : p.inputs) {
        auto place = [&](const float* f, u32 regs, bool half) {
            for (u32 i = 0; i < regs; i++) n.regs[Numbers::key(Bank::PA, at + i)] = half ? Numbers::to_half(f[i * 2]) | Numbers::to_half(f[i * 2 + 1]) << 16 : Numbers::bi(f[i]);
            at += regs; };
        if (in.varying >= 0) place(r.varying[in.varying].data(), in.varying_regs, in.varying_half);
        if (in.coord >= 0) { float c[4]; fake_texture(in.unit, r.varying[in.coord].data(), c); place(c, in.texture_regs, in.texture_regs == 2); }
    }
    usse::translate(p, true, n); usse::translate(p, false, n);
    if (p.fragment) for (int c = 0; c < 4; c++) r.out[size_t(c)] = half_colour_out ? Numbers::from_half(n.regs[Numbers::key(Bank::PA, u32(c / 2))] >> (c % 2 * 16) & 0xFFFF) : n.reg(Bank::PA, u32(c));
    else {
        for (u32 c = 0; c < 4; c++) r.position[c] = n.reg(Bank::O, c);
        if (p.out.color[0] >= 0) for (u32 c = 0; c < 4; c++) r.color[c] = n.reg(Bank::O, u32(p.out.color[0]) + c);
        for (int t = 0; t < 10; t++) if (p.out.coord[t] >= 0) for (u32 c = 0; c < u32(p.out.coord_n[t]); c++) r.coord[t][c] = n.reg(Bank::O, u32(p.out.coord[t]) + c);
        if (p.out.psize >= 0) r.psize = n.reg(Bank::O, u32(p.out.psize));
    }
    r.killed = n.killed;
}

// ---- Enough of Cg to write the sources down again
static vec operator+(vec a, vec b) { for (int i = 0; i < 4; i++) a[i] += b[i]; return a; }
static vec operator-(vec a, vec b) { for (int i = 0; i < 4; i++) a[i] -= b[i]; return a; }
static vec operator*(vec a, vec b) { for (int i = 0; i < 4; i++) a[i] *= b[i]; return a; }
static vec operator*(vec a, float k) { for (auto& x : a) x *= k; return a; }
static float dot3(vec a, vec b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static vec norm(vec a) { return a * (1 / std::sqrt(dot3(a, a))); }
static float lerp(float a, float b, float t) { return a + (b - a) * t; }
static float sat(float x) { return std::clamp(x, 0.f, 1.f); }
static vec mul(vec v, const Run& r, const char* m) { return r.u(m, 0) * v[0] + r.u(m, 1) * v[1] + r.u(m, 2) * v[2] + r.u(m, 3) * v[3]; }
static vec xyz(vec v, float w) { v[3] = w; return v; }

struct Expect { std::string name; std::function<void(const Run&, std::vector<std::pair<float, float>>&)> check; };
using Pairs = std::vector<std::pair<float, float>>;
static void same(Pairs& p, vec got, vec want, int n = 4) { for (int i = 0; i < n; i++) p.push_back({got[size_t(i)], want[size_t(i)]}); }

static void phong(const Run& r, Pairs& p, vec albedo, vec normal, float cutout) {
    bool out = albedo[3] < cutout; p.push_back({float(r.killed), float(out)}); if (out) return;
    vec N = norm(normal), L = norm(r.u("u_light_dir")), V = norm(r.u("u_eye_pos") - r.varying[0]), H = norm(L + V), m = r.u("u_mat_params"); float ndl = std::max(dot3(N, L), 0.f);
    float spec = std::pow(std::max(dot3(N, H), 0.f), std::max(m[1], 1.f)) * m[0] * float(ndl > 0);
    vec o = albedo * (r.u("u_ambient") + r.u("u_light_col") * ndl) + r.u("u_light_col") * spec; o[3] = albedo[3]; same(p, r.out, o);
}
static const std::vector<Expect> SOURCES = {
    {"sdl_clear_f", [](const Run& r, Pairs& p) { same(p, r.out, r.u("uClearColor")); }},
    {"sdl_color_f", [](const Run& r, Pairs& p) { same(p, r.out, r.varying[10]); }},
    {"sdl_texture_f", [](const Run& r, Pairs& p) { same(p, r.out, tex(r.varying[0]) * r.varying[10]); }},
    // (SDL's source has the last two the other way round, but wasn't compiled again after that change)
    {"sdl_clear_v", [](const Run& r, Pairs& p) { vec a = r.a("aPosition"); same(p, r.position, {a[0], a[1], 1, 1}); }},
    {"sdl_color_v", [](const Run& r, Pairs& p) { vec a = r.a("aPosition"); same(p, r.position, mul({a[0], a[1], .5f, 1}, r, "wvp")); same(p, r.color, r.a("aColor")); p.push_back({r.psize, 1.f}); }},
    {"sdl_texture_v", [](const Run& r, Pairs& p) { vec a = r.a("aPosition"); same(p, r.position, mul({a[0], a[1], .5f, 1}, r, "wvp")); same(p, r.color, r.a("aColor")); same(p, r.coord[0], r.a("aTexcoord"), 2); }},
    {"vita2d_clear_f", [](const Run& r, Pairs& p) { same(p, r.out, r.u("uClearColor")); }},
    {"vita2d_color_f", [](const Run& r, Pairs& p) { same(p, r.out, r.varying[10]); }},
    {"vita2d_texture_f", [](const Run& r, Pairs& p) { same(p, r.out, tex(r.varying[0])); }},
    {"vita2d_texture_tint_f", [](const Run& r, Pairs& p) { same(p, r.out, tex(r.varying[0]) * r.u("uTintColor")); }},
    {"vita2d_clear_v", [](const Run& r, Pairs& p) { vec a = r.a("aPosition"); same(p, r.position, {a[0], a[1], 1, 1}); }},
    {"vita2d_color_v", [](const Run& r, Pairs& p) { same(p, r.position, mul(xyz(r.a("aPosition"), 1), r, "wvp")); same(p, r.color, r.a("aColor")); }},
    {"vita2d_texture_v", [](const Run& r, Pairs& p) { same(p, r.position, mul(xyz(r.a("aPosition"), 1), r, "wvp")); same(p, r.coord[0], r.a("aTexcoord"), 2); }},
    {"unlit_tex_f", [](const Run& r, Pairs& p) { same(p, r.out, tex(r.varying[0]) * r.u("u_tint")); }},
    {"vcolor_f", [](const Run& r, Pairs& p) { same(p, r.out, r.varying[10]); }},
    {"depth_only_v", [](const Run& r, Pairs& p) { same(p, r.position, mul(xyz(r.a("a_pos"), 1), r, "u_mvp")); }},
    {"unlit_tex_v", [](const Run& r, Pairs& p) { same(p, r.position, mul(xyz(r.a("a_pos"), 1), r, "u_mvp")); same(p, r.coord[0], r.a("a_uv"), 2); }},
    {"vcolor_v", [](const Run& r, Pairs& p) { same(p, r.position, mul(xyz(r.a("a_pos"), 1), r, "u_mvp")); same(p, r.color, r.a("a_col")); }},
    {"yuv_video_f", [](const Run& r, Pairs& p) { vec t = tex(r.varying[0]), k = r.u("u_video_params"), g = r.u("u_tint"), o; for (int i = 0; i < 3; i++) o[i] = sat((t[i] - .5f) * k[0] + .5f + k[1]) * g[i]; o[3] = g[3]; same(p, r.out, o); }},
    {"lit_phong_v", [](const Run& r, Pairs& p) { same(p, r.position, mul(xyz(r.a("a_pos"), 1), r, "u_mvp")); same(p, r.coord[0], mul(xyz(r.a("a_pos"), 1), r, "u_model"), 3); same(p, r.coord[1], mul(xyz(r.a("a_nrm"), 0), r, "u_model"), 3); same(p, r.coord[2], r.a("a_uv"), 2); }},
    {"skybox_cube_f", [](const Run& r, Pairs& p) { same(p, r.out, tex(r.varying[0]) * r.u("u_tint")); }},
    {"skybox_cube_v", [](const Run& r, Pairs& p) { vec q = mul(xyz(r.a("a_pos"), 1), r, "u_vp_rot"); same(p, r.position, {q[0], q[1], q[3], q[3]}); same(p, r.coord[0], r.a("a_pos"), 3); }},
    {"unlit_alphatest_f", [](const Run& r, Pairs& p) { vec c = tex(r.varying[0]) * r.u("u_tint"); bool out = c[3] < r.u("u_alpha_ref")[0]; p.push_back({float(r.killed), float(out)}); if (!out) same(p, r.out, c); }},
    {"lit_fog_vcolor_f", [](const Run& r, Pairs& p) {
        vec a = tex(r.varying[1]) * r.varying[2] * r.u("u_tint"), f = r.u("u_fog_color"), o; bool out = a[3] < f[3]; p.push_back({float(r.killed), float(out)}); if (out) return;
        float ndl = std::max(dot3(norm(r.varying[0]), norm(r.u("u_light_dir"))), 0.f); vec lit = a * (r.u("u_ambient") + r.u("u_light_col") * ndl);
        for (int i = 0; i < 3; i++) o[i] = lerp(lit[i], f[i], sat(r.varying[3][0])); o[3] = a[3]; same(p, r.out, o); }},
    {"lit_phong_f", [](const Run& r, Pairs& p) { phong(r, p, tex(r.varying[2]), r.varying[1], r.u("u_mat_params")[2]); }},
    {"lit_normalmap_f", [](const Run& r, Pairs& p) {
        vec n = norm(r.varying[1]), t = r.varying[2], uv = r.varying[3]; float w = t[3]; t = norm(t - n * dot3(n, t));
        vec b = vec{n[1] * t[2] - n[2] * t[1], n[2] * t[0] - n[0] * t[2], n[0] * t[1] - n[1] * t[0], 0} * w, k = tex(uv, 1) * 2 - vec{1, 1, 1, 1}; float s = std::max(r.u("u_mat_params")[2], 0.f);
        phong(r, p, tex(uv), t * (k[0] * s) + b * (k[1] * s) + n * k[2], r.u("u_mat_params")[3]); }},
    {"lit_shadow_f", [](const Run& r, Pairs& p) {
        vec a = tex(r.varying[1]), c = r.varying[2], k = r.u("u_shadow_params"), o; float ndl = std::max(dot3(norm(r.varying[0]), norm(r.u("u_light_dir"))), 0.f), w = std::max(c[3], .0001f), z = c[2] / w - k[0], vis = 1;
        float x = c[0] / w * .5f + .5f, y = .5f - c[1] / w * .5f;
        if (x >= 0 && x <= 1 && y >= 0 && y <= 1 && z <= 1) { float sum = 0; for (float i : {-1.f, 1.f}) for (float j : {-1.f, 1.f}) sum += z <= tex({x + i * k[1], y + j * k[2], 0, 0}, 1)[0]; vis = lerp(1 - k[3], 1, sum / 4); }
        o = a * (r.u("u_ambient") + r.u("u_light_col") * (ndl * vis)); o[3] = a[3]; same(p, r.out, o); }},
    {"shadow_lit_f", [](const Run& r, Pairs& p) {
        vec c = r.varying[2]; float ndl = std::max(dot3(norm(r.varying[0]), norm(r.u("u_light_dir"))), 0.f), z = c[2] / c[3], s = 1, x = c[0] / c[3] * .5f + .5f, y = .5f - c[1] / c[3] * .5f;
        if (x > .01f && x < .99f && y > .01f && y < .99f && z >= 0 && z <= 1 && z - .004f > tex({x, y, 0, 0}, 1)[0]) s = .3f;
        vec o = tex(r.varying[1]) * r.u("u_tint"); float l = .24f + .76f * ndl * s; o = {o[0] * l, o[1] * l, o[2] * l, o[3]}; same(p, r.out, o); }},
    {"blend_composite_f", [](const Run& r, Pairs& p) {
        vec s = tex(r.varying[0]) * r.u("u_tint"), d = tex(r.varying[0], 1), m = r.u("u_blend_mode"), o; float k = sat(s[3] * m[1]);
        for (int i = 0; i < 3; i++) { float b = m[0] < .5f ? 1 - (1 - s[i]) * (1 - d[i]) : m[0] < 1.5f ? (d[i] < .5f ? 2 * d[i] * s[i] : 1 - 2 * (1 - d[i]) * (1 - s[i])) : m[0] < 2.5f ? std::fabs(d[i] - s[i]) : sat(d[i] + s[i]); o[i] = lerp(d[i], b, k); }
        o[3] = d[3]; same(p, r.out, o); }},
    {"shadow_lit_v", [](const Run& r, Pairs& p) { vec a = xyz(r.a("a_pos"), 1); same(p, r.position, mul(a, r, "u_mvp")); same(p, r.coord[0], mul(xyz(r.a("a_nrm"), 0), r, "u_model"), 3); same(p, r.coord[1], r.a("a_uv"), 2); same(p, r.coord[2], mul(mul(a, r, "u_model"), r, "u_light_vp")); }},
    {"lit_shadow_v", [](const Run& r, Pairs& p) { vec a = xyz(r.a("a_pos"), 1); same(p, r.position, mul(a, r, "u_mvp")); same(p, r.coord[0], mul(xyz(r.a("a_nrm"), 0), r, "u_model"), 3); same(p, r.coord[1], r.a("a_uv"), 2); same(p, r.coord[2], mul(mul(a, r, "u_model"), r, "u_light_vp")); }},
    {"lit_normalmap_v", [](const Run& r, Pairs& p) { vec a = xyz(r.a("a_pos"), 1); same(p, r.position, mul(a, r, "u_mvp")); same(p, r.coord[0], mul(a, r, "u_model"), 3); same(p, r.coord[1], mul(xyz(r.a("a_nrm"), 0), r, "u_model"), 3); same(p, r.coord[2], xyz(mul(xyz(r.a("a_tan"), 0), r, "u_model"), r.a("a_tan")[3])); same(p, r.coord[3], r.a("a_uv"), 2); }},
    {"lit_fog_vcolor_v", [](const Run& r, Pairs& p) { vec a = xyz(r.a("a_pos"), 1), w = mul(a, r, "u_model"), d = w - r.u("u_eye_pos"), k = r.u("u_fog_params"); same(p, r.position, mul(a, r, "u_mvp")); same(p, r.coord[0], mul(xyz(r.a("a_nrm"), 0), r, "u_model"), 3); same(p, r.coord[1], r.a("a_uv"), 2); same(p, r.coord[2], r.a("a_col")); p.push_back({r.coord[3][0], sat((std::sqrt(dot3(d, d)) - k[0]) * k[1])}); }},
    {"cube_f", [](const Run& r, Pairs& p) { float l = .28f + .72f * std::max(dot3(norm(r.varying[0]), norm({.45f, .8f, .6f, 0})), 0.f); vec o = tex(r.varying[1]) * r.u("u_tint"); same(p, r.out, {o[0] * l, o[1] * l, o[2] * l, o[3]}); }},
    {"cube_v", [](const Run& r, Pairs& p) { same(p, r.position, mul(xyz(r.a("a_pos"), 1), r, "u_mvp")); same(p, r.coord[0], mul(xyz(r.a("a_nrm"), 0), r, "u_model"), 3); same(p, r.coord[1], r.a("a_uv"), 2); }},
    {"quad_f", [](const Run& r, Pairs& p) { same(p, r.out, tex(r.varying[0])); }},
    {"quad_v", [](const Run& r, Pairs& p) { vec a = r.a("a_pos"); same(p, r.position, {a[0], a[1], 0, 1}); same(p, r.coord[0], r.a("a_uv"), 2); }},
    {"skinned_lit_v", [](const Run& r, Pairs& p) {
        vec b = r.a("a_bones"), k = r.a("a_weights"), sp{}, sn{}; auto by = [&](vec v, float bone) { int i = int(bone) * 4; return r.u("u_bones", i) * v[0] + r.u("u_bones", i + 1) * v[1] + r.u("u_bones", i + 2) * v[2] + r.u("u_bones", i + 3) * v[3]; };
        for (size_t i = 0; i < 4; i++) { sp = sp + by(xyz(r.a("a_pos"), 1), b[i]) * k[i]; sn = sn + by(xyz(r.a("a_nrm"), 0), b[i]) * k[i]; }
        same(p, r.position, mul(xyz(sp, 1), r, "u_mvp")); same(p, r.coord[0], mul(xyz(sp, 1), r, "u_model"), 3); same(p, r.coord[1], mul(xyz(sn, 0), r, "u_model"), 3); same(p, r.coord[2], r.a("a_uv"), 2); }},
    {"post_fx_v", [](const Run& r, Pairs& p) { vec a = r.a("a_pos"); same(p, r.position, {a[0], a[1], 0, 1}); same(p, r.coord[0], r.a("a_uv"), 2); }},
    {"shadow_depth_f", [](const Run& r, Pairs& p) { same(p, r.out, {1, 1, 1, 1}); }},
    {"depth_only_f", [](const Run& r, Pairs& p) { same(p, r.out, {0, 0, 0, 1}); }},
    {"shadow_depth_v", [](const Run& r, Pairs& p) { same(p, r.position, mul(xyz(r.a("a_pos"), 1), r, "u_light_mvp")); }},
    {"post_fx_f", [](const Run& r, Pairs& p) {
        vec s = tex(r.varying[0]), k = r.u("u_params"), c = s * std::max(k[0], .001f), o; for (auto& x : c) x = x / (1 + x);
        float l = dot3(c, {.2126f, .7152f, .0722f}), dx = r.varying[0][0] * 2 - 1, dy = r.varying[0][1] * 2 - 1, v = sat(1 - (dx * dx + dy * dy) * k[2]);
        for (int i = 0; i < 3; i++) o[i] = std::pow(std::max((l + (c[i] - l) * k[3]) * v, 0.f), k[1]); o[3] = s[3]; same(p, r.out, o); }},
};

// None of the public shaders has a loop, so these are written by hand.
static gxp::Program by_hand(std::vector<u64> code) {
    gxp::Program p{}; p.fragment = false; p.size = 0; p.primary = std::move(code); p.pa_count = p.sa_count = p.default_uniforms = 4; p.containers = {{gxp::Program::DEFAULT_UNIFORMS, 0, 4}};
    p.parameters = {{"a", gxp::Parameter::Attribute, 0, 4, 0, 0, 0, 1, 0}}; p.out.color[0] = p.out.color[1] = p.out.fog = p.out.psize = -1; for (int& c : p.out.coord) c = -1;
    return p;
}
constexpr u64 add(u32 r, u32 pred = 0) { return u64(0x08800080 | pred << 24) << 32 | 0x20001000 | r << 22 | r << 6; }  // r[r * 2] += pa0
constexpr u64 below(u32 r) { return u64(0x48808401) << 32 | 0x30038000 | r << 7; }                                      // p0 = r[r * 2] < sa0
constexpr u64 jump(i32 by, u32 pred = 0) { return u64(0xF8000040 | pred << 24) << 32 | (u32(by) & 0xFFFFF); }          // pred: 1 is p0, 5 is not p0
struct Hand { const char* name; gxp::Program p; float r[4]; };                                                           // with pa0 = 1 and sa0 = 5.5
static const std::vector<Hand> BY_HAND = {
    {"loop", by_hand({add(0), below(0), jump(-2, 1), add(1)}), {6, 1, 0, 0}},
    {"loop_left_early", by_hand({add(0), below(0), jump(3, 5), add(1), jump(-4), add(2)}), {6, 5, 1, 0}},
    {"loop_entered_at_its_test", by_hand({jump(2), add(0), below(0), jump(-2, 1), add(1)}), {6, 1, 0, 0}},
    {"loop_in_a_loop", by_hand({add(0), add(1), below(0), jump(-3, 1), add(2), below(2), jump(-6, 1)}), {11, 11, 6, 0}},
    {"loop_with_two_ways_back", by_hand({add(0), below(0), jump(-2, 1), add(1), below(1), jump(-5, 1), add(2)}), {11, 6, 1, 0}},
    {"loop_never_done_after_jumping_it", by_hand({jump(4), add(0), below(0), jump(-2, 1), add(1)}), {0, 1, 0, 0}},
};
// Nor has any of them bitwise instructions, tests on whole numbers, or texture reads at a chosen level. Whether a real Vita agrees is for tests/shadertest to say.
// The fields: which instruction, its variant, inverted, turned by; then where to, and from. Each writes a register from r8, and r9 or a number.
constexpr u64 bits(u32 op, u32 other, u32 to, u32 imm, bool inv = false, u32 rot = 0) { return u64(op << 27 | 1 << 23 | 1 << 16 | u32(inv) << 11 | rot << 6 | (imm >> 14 & 3) << 4 | other << 3) << 32 | 2u << 28 | to << 21 | (imm >> 7 & 127) << 14 | 8 << 7 | (imm & 127); }
constexpr u64 bits_r(u32 op, u32 other, u32 to, bool inv = false) { return u64(op << 27 | 1 << 23 | u32(inv) << 11 | other << 3) << 32 | to << 21 | 8 << 7 | 9; }
constexpr u64 test_bits(u32 alu, u32 sign, u32 zero, bool both, u32 pred, u32 imm) { return u64(9u << 27 | 1 << 23 | 1 << 16 | sign << 10 | zero << 8 | u32(both) << 7 | pred << 2) << 32 | 2u << 28 | alu << 14 | 8 << 7 | imm; }
constexpr u64 when(u64 w, u32 pred) { return w | u64(pred) << 56; }
struct Bits { const char* name; std::vector<u64> code; std::vector<u32> r; };                                              // with r8 = f0f0ff05, r9 = 3c3c0ff4
static const std::vector<Bits> BITWISE = {
    {"and_or_xor", {bits_r(10, 0, 0), bits_r(10, 1, 1), bits_r(11, 0, 2), bits_r(10, 0, 3, true)}, {0x30300F04, 0xFCFCFFF5, 0xCCCCF0F1, 0xC0C0F001}},
    {"numbers", {bits(10, 0, 0, 0xFF00), bits(10, 0, 1, 0xFF00, false, 16), bits(10, 0, 2, 1, true), bits(10, 1, 3, 0x3FF8)}, {0x0000FF00, 0xF0000000, 0xF0F0FF04, 0xF0F0FFFD}},
    {"shifts", {bits(12, 0, 0, 4), bits(13, 0, 1, 4), bits(13, 1, 2, 4), bits(12, 1, 3, 4), bits(12, 0, 4, 33), bits(13, 1, 5, 40)}, {0x0F0FF050, 0x0F0F0FF0, 0xFF0F0FF0, 0x0F0FF05F, 0, 0xFFFFFFFF}},
    {"tests", {test_bits(0x30, 0, 2, true, 0, 1), when(bits(10, 1, 0, 0), 1), test_bits(0x30, 0, 2, true, 1, 2), when(bits(10, 1, 1, 0), 2), test_bits(0x1C, 1, 0, true, 2, 0), when(bits(10, 1, 2, 0), 3)}, {0xF0F0FF05, 0, 0xF0F0FF05}},
};
constexpr u64 look(u32 kind, u32 shape = 1) { return u64(0x1Cu << 27 | 3u << 14 | shape << 10 | kind << 8 | (kind ? 0 : 1 << 16)) << 32 | 3u << 30 | (kind ? 0u : 2u) << 28 | 4 << 14 | 2 << 7 | (kind ? 8 : 0); } // r0 from the texture at r8, and r16
static void save(const std::string& dir, const std::string& name, const gxp::Program& p) { // to look at, or for spirv-val
    if (dir.empty()) return;
    std::vector<spirv::Attribute> at; for (auto& q : p.parameters) if (q.category == gxp::Parameter::Attribute) at.push_back({u16(q.resource), u8(q.components), q.type == 1, false, false});
    auto w = p.fragment ? spirv::fragment(p) : spirv::vertex(p, at); FILE* f = fopen((dir + "/" + name + ".spv").c_str(), "wb"); if (f) { fwrite(w.data(), 4, w.size(), f); fclose(f); }
}

int main(int argc, char** argv) {
    std::string dir = "tests/shaders/programs", out = argc > 2 && std::string(argv[1]) == "--save" ? argv[2] : ""; int good = 0, wrong = 0, later = 0;
    for (auto& h : BY_HAND) {
        Numbers n; n.reg(Bank::PA, 0, 1); n.reg(Bank::SA, 0, 5.5f); usse::translate(h.p, false, n); bool ok = true; for (u32 i = 0; i < 4; i++) ok &= n.reg(Bank::R, i * 2) == h.r[i];
        printf("%s %s\n", ok ? "ok     " : "WRONG  ", h.name); if (!ok) printf("          got %g %g %g\n", n.reg(Bank::R, 0), n.reg(Bank::R, 2), n.reg(Bank::R, 4)); ok ? good++ : wrong++; save(out, h.name, h.p);
    }
    for (auto& h : BITWISE) {
        Numbers n; n.regs[Numbers::key(Bank::R, 8)] = 0xF0F0FF05; n.regs[Numbers::key(Bank::R, 9)] = 0x3C3C0FF4; auto p = by_hand(h.code); usse::translate(p, false, n); bool ok = true; for (u32 i = 0; i < h.r.size(); i++) ok &= n.regs[Numbers::key(Bank::R, i)] == h.r[i];
        printf("%s %s\n", ok ? "ok     " : "WRONG  ", h.name); if (!ok) for (u32 i = 0; i < h.r.size(); i++) printf("          r%u got %08x want %08x\n", i, n.regs[Numbers::key(Bank::R, i)], h.r[i]); ok ? good++ : wrong++; save(out, h.name, p);
    }
    for (u32 k = 0; k < 8; k++) { // plain, biased, at a level, with slopes; flat, then cube
        Numbers n; n.texture = fake_texture; for (u32 i = 0; i < 16; i++) n.reg(Bank::R, 8 + i, float(i) * .25f); u32 kind = k & 3; bool cube = k > 3; auto p = by_hand({look(kind, cube ? 2 : 1)}); p.samplers[4] = 5; usse::translate(p, false, n);
        vec want = tex({0, .25f, 0, 0}, 5); const std::vector<float> extra[2][4] = {{{}, {2}, {2}, {2, 2.25f, 2.5f, 2.75f}}, {{}, {2}, {2}, {2, 2.25f, 2.5f, 3, 3.25f, 3.5f}}}; bool ok = u32(n.last.how) == kind && n.last.unit == 5 && n.last.cube == cube;
        for (u32 i = 0; i < 4; i++) ok &= std::fabs(n.reg(Bank::R, i) - want[i]) < 1e-5f; // (some compilers fuse sums in one place and not another)
         for (u32 i = 0; i < extra[cube][kind].size(); i++) ok &= n.extra[i] == extra[cube][kind][i];
        std::string name = fmt("look_%u%s", kind, cube ? "_cube" : ""); printf("%s %s\n", ok ? "ok     " : "WRONG  ", name.c_str()); ok ? good++ : wrong++; save(out, name + "_v", p); p.fragment = true; p.result = {0, 0, 4}; save(out, name + "_f", p);
    }
    std::vector<std::filesystem::path> files; for (auto& e : std::filesystem::directory_iterator(dir)) if (e.path().extension() == ".gxp") files.push_back(e.path()); std::sort(files.begin(), files.end());
    for (auto& f : files) {
        std::string name = f.stem().string(); auto e = std::find_if(SOURCES.begin(), SOURCES.end(), [&](auto& x) { return x.name == name; });
        try {
            Bytes d = read_file(f.string()); gxp::Program p = gxp::parse(d.data(), d.size()); save(out, name, p); std::mt19937 rng(7); float worst = 0; int bad = 0; Pairs first;
            for (int i = 0; i < 200; i++) {
                Run r; execute(p, r, rng, true); if (e == SOURCES.end()) continue;
                Pairs v; e->check(r, v); bool ok = true;
                for (auto& [got, want] : v) { if (std::isnan(want) || std::isinf(want) || std::fabs(want) > 60000) continue; float err = std::fabs(got - want) / std::max(1.f, std::fabs(want)); worst = std::max(worst, err); ok &= err < .004f; }
                if (!ok && !bad++) first = v;
            }
            if (e == SOURCES.end()) { printf("runs    %s (nothing to compare with yet)\n", name.c_str()); later++; continue; }
            printf("%s %s (worst error %.5f)\n", bad ? "WRONG  " : "ok     ", name.c_str(), worst); bad ? wrong++ : good++;
            if (bad) for (auto& [g, w] : first) printf("          got %10.5f  want %10.5f%s\n", g, w, std::fabs(g - w) > .004f * std::max(1.f, std::fabs(w)) ? "  <--" : "");
        } catch (const std::exception& x) { printf("later   %s: %s\n", name.c_str(), x.what()); later++; if (e != SOURCES.end()) wrong++; }
    }
    printf("%d right, %d wrong, %d for later\n", good, wrong, later); return wrong != 0;
}
