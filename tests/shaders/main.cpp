// SPDX-License-Identifier: GPL-3.0-or-later
// Runs public shaders on random inputs and compares each with its source, written out again here.
// The programs are from VitaGXM (MIT, hypnomalice) and SDL (zlib): see THIRD_PARTY.md.
#include "numbers.h"
#include "formats.h"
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
        if (q.category == gxp::Parameter::Sampler) continue;
        auto& x = (q.category == gxp::Parameter::Attribute ? r.attribute : r.uniform)[q.name]; x.resize(std::max(4u, q.array * 4));
        for (auto& f : x) f = any(rng);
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
    usse::translate(p.secondary, true, n); usse::translate(p.primary, false, n);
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
static float sat(float x) { return std::clamp(x, 0.f, 1.f); }
static vec mul(vec v, const Run& r, const char* m) { return r.u(m, 0) * v[0] + r.u(m, 1) * v[1] + r.u(m, 2) * v[2] + r.u(m, 3) * v[3]; }
static vec xyz(vec v, float w) { v[3] = w; return v; }

struct Expect { std::string name; std::function<void(const Run&, std::vector<std::pair<float, float>>&)> check; };
using Pairs = std::vector<std::pair<float, float>>;
static void same(Pairs& p, vec got, vec want, int n = 4) { for (int i = 0; i < n; i++) p.push_back({got[size_t(i)], want[size_t(i)]}); }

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
    {"post_fx_f", [](const Run& r, Pairs& p) {
        vec s = tex(r.varying[0]), k = r.u("u_params"), c = s * std::max(k[0], .001f), o; for (auto& x : c) x = x / (1 + x);
        float l = dot3(c, {.2126f, .7152f, .0722f}), dx = r.varying[0][0] * 2 - 1, dy = r.varying[0][1] * 2 - 1, v = sat(1 - (dx * dx + dy * dy) * k[2]);
        for (int i = 0; i < 3; i++) o[i] = std::pow(std::max((l + (c[i] - l) * k[3]) * v, 0.f), k[1]); o[3] = s[3]; same(p, r.out, o); }},
};

int main(int argc, char** argv) {
    std::string dir = argc > 1 ? argv[1] : "tests/shaders/programs"; int good = 0, wrong = 0, later = 0;
    std::vector<std::filesystem::path> files; for (auto& e : std::filesystem::directory_iterator(dir)) if (e.path().extension() == ".gxp") files.push_back(e.path()); std::sort(files.begin(), files.end());
    for (auto& f : files) {
        std::string name = f.stem().string(); auto e = std::find_if(SOURCES.begin(), SOURCES.end(), [&](auto& x) { return x.name == name; });
        try {
            Bytes d = read_file(f.string()); gxp::Program p = gxp::parse(d.data(), d.size()); std::mt19937 rng(7); float worst = 0; int bad = 0; Pairs first;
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
