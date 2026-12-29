// SPDX-License-Identifier: GPL-3.0-or-later
// ScePvf and ScePgf, the two font libraries, both drawn with FreeType. The fonts are the user's own, from their
// Vita (sa0:data/font), or else whatever this device has that's nearest. Sony's older bitmap fonts (.pgf) aren't
// read yet: programs that ask for one get the outline font for the same language instead.
#include "hle.h"
#include <algorithm>
#include <cmath>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_BITMAP_H
#include FT_TRUETYPE_TABLES_H
namespace fs = std::filesystem;

static constexpr u32 NOMEMORY = 0x80460001, LIBID = 0x80460002, ARG = 0x80460003, NOFILE = 0x80460004, BADDATA = 0x8046000B, NOSUPPORT = 0x8046000E, NOGLYPH = 0x8046000F;
enum : u16 { ANY = 0, JAPANESE = 1, LATIN = 2, KOREAN = 3, CHINESE = 4 };

struct SystemFont { std::string path, file, name, style_name; int index = 0; u16 language = 0, family = 1, style = 1; float weight = 400; };
struct Face {                                    // an open font
    FT_Face ft = nullptr; std::shared_ptr<Bytes> bytes; SystemFont about; u32 lib = 0; bool spare = false; // `spare` once others may fill its gaps
    float h = 0, v = 0, embolden = 0, skew_x = 0, skew_y = 0;
    ~Face() { if (ft) FT_Done_Face(ft); }
};
struct FontLib { float hres = 128, vres = 128, em = 1; u32 alt = '_'; };
struct Fonts {
    FT_Library ft = nullptr; std::vector<SystemFont> list; bool own = false; // `own`: they're from a Vita
    std::map<u32, FontLib> libs; std::map<u32, std::unique_ptr<Face>> faces; std::map<int, std::unique_ptr<Face>> spares; u32 next = 0x10000;
    ~Fonts() { faces.clear(); spares.clear(); if (ft) FT_Done_FreeType(ft); }
    u32 id() { return next += 16; }
};

static void describe(FT_Face f, SystemFont& s) {
    if (f->family_name) s.name = f->family_name;
    if (f->style_name) s.style_name = f->style_name;
    bool bold = f->style_flags & FT_STYLE_FLAG_BOLD, slant = f->style_flags & FT_STYLE_FLAG_ITALIC; s.style = bold ? (slant ? 6 : 5) : slant ? 2 : 1; s.weight = bold ? 700.f : 400.f;
    if (auto* o = static_cast<TT_OS2*>(FT_Get_Sfnt_Table(f, FT_SFNT_OS2))) { if (o->usWeightClass) s.weight = o->usWeightClass; if (o->panose[0] == 2 && o->panose[1] >= 2 && o->panose[1] <= 10) s.family = 2; }
    std::string n = s.name; for (char& c : n) c = char(std::tolower(u8(c)));
    if (n.find("round") != std::string::npos || n.find("maru") != std::string::npos) s.family = 3;
    else if (n.find("sans") != std::string::npos || n.find("gothic") != std::string::npos) s.family = 1;
    else if (n.find("serif") != std::string::npos || n.find("mincho") != std::string::npos) s.family = 2;
}
static u16 language_of(const std::string& file) { // Sony names them for it: ltn0, jpn0, kr0, cn0
    auto is = [&](const char* p) { return file.rfind(p, 0) == 0; };
    return is("jpn") ? JAPANESE : is("kr") ? KOREAN : is("cn") ? CHINESE : LATIN;
}
static Fonts& fonts(Env& e) {
    if (e.fonts) return *static_cast<Fonts*>(e.fonts.get());
    auto f = std::make_shared<Fonts>(); if (FT_Init_FreeType(&f->ft)) throw Error("the font engine wouldn't start");
    auto add = [&](const fs::path& p, int index, u16 language, const std::string& file) {
        FT_Face t; if (FT_New_Face(f->ft, p.c_str(), index, &t)) return false;
        if (!FT_IS_SCALABLE(t)) { FT_Done_Face(t); return false; }
        SystemFont s; s.path = p; s.index = index; s.file = file; describe(t, s); s.language = language; FT_Done_Face(t); f->list.push_back(s); return true; };
    std::error_code x; std::vector<fs::path> found;
    if (!e.vfs.data.empty()) for (auto& i : fs::directory_iterator(e.vfs.data / "sa0/data/font/pvf", x)) if (i.is_regular_file(x)) found.push_back(i.path());
    // ltn0 before ltn1, and ltn2 before ltn10
    auto key = [](const fs::path& p) { std::string n = p.filename().string(); u32 v = 0; size_t i = n.find_first_of("0123456789"); for (size_t k = i; k < n.size() && k < i + 6 && std::isdigit(u8(n[k])); k++) v = v * 10 + u32(n[k] - '0'); return std::make_tuple(n.substr(0, i), v, n); };
    std::sort(found.begin(), found.end(), [&](auto& a, auto& b) { return key(a) < key(b); });
    for (auto& p : found) { std::string n = p.filename().string(); for (char& c : n) c = char(std::tolower(u8(c))); add(p, 0, language_of(n), p.filename().string()); }
    f->own = !f->list.empty();
    if (!f->own) {
        struct Standin { u16 language; const char* file; std::vector<std::pair<const char*, int>> places; };
        static const std::vector<Standin> S = {
            {LATIN, "ltn0.pvf", {{"/system/fonts/Roboto-Regular.ttf", 0}, {"/system/fonts/DroidSans.ttf", 0}, {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", 0}, {"/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", 0}}},
            {LATIN, "ltn4.pvf", {{"/system/fonts/Roboto-Bold.ttf", 0}, {"/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", 0}, {"/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf", 0}}},
            {JAPANESE, "jpn0.pvf", {{"/system/fonts/NotoSansCJK-Regular.ttc", 0}, {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 0}, {"/usr/share/fonts/truetype/fonts-japanese-gothic.ttf", 0}}},
            {KOREAN, "kr0.pvf", {{"/system/fonts/NotoSansCJK-Regular.ttc", 1}, {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 1}}},
            {CHINESE, "cn0.pvf", {{"/system/fonts/NotoSansCJK-Regular.ttc", 2}, {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 2}}}};
        for (auto& s : S) for (auto& [p, i] : s.places) if (add(p, i, s.language, s.file)) break;
    }
    if (f->list.empty()) e.problem("There are no fonts for this program's text. Fonts copied from a Vita would do it.");
    logf(Log::Info, "fonts: %zu %s", f->list.size(), f->own ? "from a Vita" : "of this device's own");
    e.fonts = f; return *f;
}
#define F fonts(e)
static FontLib* lib(Env& e, u32 id) { auto it = F.libs.find(id); return it == F.libs.end() ? nullptr : &it->second; }
static Face* face(Env& e, u32 id) { auto it = F.faces.find(id); return it == F.faces.end() ? nullptr : it->second.get(); }
static void done(Env& e, Ptr<u32> error, u32 v) { if (error) error.write(e, v); }

// ---- Sizes and glyphs
static void set_size(Env& e, Face& f, FontLib& l) {
    (void)e; auto fixed = [](float v) { return FT_F26Dot6(std::lround(std::clamp(v, 0.5f, 1000.f) * 64)); }; auto dpi = [](float v) { return FT_UInt(std::lround(std::clamp(v, 1.f, 2000.f))); };
    FT_Set_Char_Size(f.ft, fixed(f.h), fixed(f.v), dpi(l.hres), dpi(l.vres));
}
struct Glyph { FT_Face ft = nullptr; u32 w = 0, h = 0; i32 left = 0, top = 0, m[10]{}; }; // metrics in the order of the Vita's structures, 1/64ths of a pixel
// Leaves the outline in ft->glyph, sized and styled.
static bool load(Env& e, Face& f, u32 c, Glyph& g, bool measure = true) {
    FontLib* l = lib(e, f.lib); if (!l) return false;
    FT_Face t = f.ft; u32 i = FT_Get_Char_Index(t, c); set_size(e, f, *l);
    if (!i && f.spare) for (size_t k = 0; k < F.list.size() && !i; k++) { // a font for any language: another may have it
        auto& s = F.list[k]; if (s.language == f.about.language || s.style != 1) continue;
        auto& sp = F.spares[int(k)]; if (!sp) { sp = std::make_unique<Face>(); if (FT_New_Face(F.ft, s.path.c_str(), s.index, &sp->ft)) sp->ft = nullptr; }
        if (sp->ft && (i = FT_Get_Char_Index(sp->ft, c))) { sp->h = f.h; sp->v = f.v; set_size(e, *sp, *l); t = sp->ft; }
    }
    if (!i) i = FT_Get_Char_Index(t, l->alt);
    if (!i || FT_Load_Glyph(t, i, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP)) return false;
    FT_GlyphSlot s = t->glyph; FT_Outline* o = &s->outline;
    if (s->format != FT_GLYPH_FORMAT_OUTLINE) return false;
    if (f.embolden) FT_Outline_Embolden(o, FT_Pos(f.embolden * float(t->size->metrics.y_ppem) * 64 / 1000));
    if (f.skew_x || f.skew_y) { FT_Matrix m{0x10000, FT_Fixed(std::tan(f.skew_x * 3.14159265f / 180) * 65536), FT_Fixed(std::tan(f.skew_y * 3.14159265f / 180) * 65536), 0x10000}; FT_Outline_Transform(o, &m); }
    g.ft = t; if (!measure) return true;
    FT_BBox b; FT_Outline_Get_CBox(o, &b); if (!o->n_points) b = {0, 0, 0, 0};
    i32 x0 = i32(b.xMin >> 6), x1 = i32((b.xMax + 63) >> 6), y0 = i32(b.yMin >> 6), y1 = i32((b.yMax + 63) >> 6);
    g.w = u32(x1 - x0); g.h = u32(y1 - y0); g.left = x0; g.top = y1;
    const i32 m[10] = {i32(b.xMax - b.xMin), i32(b.yMax - b.yMin), i32(b.yMax), i32(b.yMin), i32(b.xMin), i32(b.yMax), i32(s->metrics.vertBearingX), i32(s->metrics.vertBearingY), i32(s->metrics.horiAdvance), i32(s->metrics.vertAdvance)};
    std::copy(m, m + 10, g.m); return true;
}
static u32 bits_of(u32 format) { switch (format) { case 0: case 1: return 4; case 2: return 8; case 3: return 24; case 4: return 32; default: return 0; } }
// Draws into the program's own picture. `origin`: the position given is the pen's, on the baseline (ScePvf), rather than the corner of the glyph's box (ScePgf).
static u32 draw(Env& e, u32 id, u32 c, u32 image, bool origin, const i32* clip) {
    Face* f = face(e, id); if (!f) return LIBID;
    if (!image) return ARG;
    u32 format = e.mem.read<u32>(image), w = e.mem.read<u16>(image + 12), h = e.mem.read<u16>(image + 14), pitch = e.mem.read<u16>(image + 16), to = e.mem.read<u32>(image + 20), bits = bits_of(format);
    i32 x = e.mem.read<i32>(image + 4), y = e.mem.read<i32>(image + 8);
    if (!bits || !to) return ARG;
    if (w * bits > pitch * 8) w = pitch * 8 / bits;
    Glyph g; if (!load(e, *f, c, g)) return NOGLYPH;
    if (!w || !h || !g.w || !g.h) return 0;
    if (g.w > 4096 || g.h > 4096) return NOMEMORY; // (no picture is bigger)
    if (!origin) { x -= g.left * 64; y += g.top * 64; }
    FT_GlyphSlot s = g.ft->glyph; FT_Outline_Translate(&s->outline, x & 63, y & 63 ? 64 - (y & 63) : 0); // parts of a pixel
    i32 px = x >> 6, py = (y + 63) >> 6; if (FT_Render_Glyph(s, FT_RENDER_MODE_NORMAL)) return NOGLYPH;
    i32 x0 = px + s->bitmap_left, y0 = py - s->bitmap_top; u8* p = e.mem.host(to, pitch * h);
    i32 cx0 = 0, cy0 = 0, cx1 = i32(w), cy1 = i32(h); if (clip) { cx0 = std::max(cx0, clip[0]); cy0 = std::max(cy0, clip[1]); cx1 = i32(std::min<i64>(cx1, i64(clip[0]) + clip[2])); cy1 = i32(std::min<i64>(cy1, i64(clip[1]) + clip[3])); }
    for (i32 r = 0; r < i32(s->bitmap.rows); r++) for (i32 q = 0; q < i32(s->bitmap.width); q++) {
        i32 dx = x0 + q, dy = y0 + r; if (dx < cx0 || dy < cy0 || dx >= cx1 || dy >= cy1) continue;
        u8 v = s->bitmap.buffer[r * s->bitmap.pitch + q]; if (!v) continue;
        u8* row = p + size_t(dy) * pitch;
        if (bits == 4) { u8& b = row[dx / 2]; bool high = (dx & 1) != (format == 1); u8 old = high ? b >> 4 : b & 15, now = std::max<u8>(old, v >> 4); b = high ? u8((b & 15) | now << 4) : u8((b & 0xF0) | now); }
        else for (u32 k = 0; k < bits / 8; k++) { u8& b = row[dx * i32(bits) / 8 + i32(k)]; b = std::max(b, v); }
    }
    return 0;
}

// ---- Choosing and opening
struct Wanted { float weight = 0; u16 family = 0, style = 0, language = 0; std::string name, file; };
static int choose(Env& e, const Wanted& w, bool exact) {
    int best = -1, score = -1;
    auto same = [](const std::string& a, const std::string& b) { return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::tolower(u8(x)) == std::tolower(u8(y)); }); };
    for (size_t i = 0; i < F.list.size(); i++) {
        auto& s = F.list[i]; int n = 0; bool all = true; auto mark = [&](bool asked, bool ok, int worth) { if (!asked) return; if (ok) n += worth; else all = false; };
        mark(!w.file.empty(), same(w.file, s.file), 64); mark(!w.name.empty(), same(w.name, s.name), 32); mark(w.language, w.language == s.language || (w.language == 5 && s.language != LATIN), 16);
        mark(w.style, w.style == s.style, 4); mark(w.family, w.family == s.family, 2); mark(w.weight > 0, std::fabs(w.weight - s.weight) < 51, 1);
        if (!w.language && s.language == LATIN) n += 8; // anything will do: the everyday one
        if (!w.style && s.style == 1) n += 1;
        if (exact && !all) continue;
        if (n > score) { score = n; best = int(i); }
    }
    return best;
}
static u32 open_index(Env& e, u32 lib_id, int index, Ptr<u32> error) {
    if (!lib(e, lib_id)) { done(e, error, LIBID); return 0; }
    if (index < 0 || size_t(index) >= F.list.size()) { done(e, error, ARG); return 0; }
    auto f = std::make_unique<Face>(); f->about = F.list[size_t(index)]; f->lib = lib_id; f->h = f->v = 10.125f; f->spare = f->about.language == LATIN;
    if (FT_New_Face(F.ft, f->about.path.c_str(), f->about.index, &f->ft)) { f->ft = nullptr; done(e, error, NOFILE); return 0; }
    u32 id = F.id(); F.faces[id] = std::move(f); done(e, error, 0); return id;
}
static u32 open_bytes(Env& e, u32 lib_id, std::shared_ptr<Bytes> b, u32 sub, Ptr<u32> error) {
    if (!lib(e, lib_id)) { done(e, error, LIBID); return 0; }
    if (b->size() > 8 && !std::memcmp(b->data() + 4, "PGF0", 4)) { // one of the older kind
        e.problem("This program has a font of its own in Sony's older format, which isn't read yet, so its text looks different."); return open_index(e, lib_id, choose(e, {}, false), error); }
    auto f = std::make_unique<Face>(); f->bytes = b; f->lib = lib_id; f->h = f->v = 10.125f;
    if (FT_New_Memory_Face(F.ft, b->data(), FT_Long(b->size()), FT_Long(sub), &f->ft)) { f->ft = nullptr; done(e, error, BADDATA); return 0; }
    if (!FT_IS_SCALABLE(f->ft)) { done(e, error, NOSUPPORT); return 0; }
    describe(f->ft, f->about); f->about.language = LATIN; u32 id = F.id(); F.faces[id] = std::move(f); done(e, error, 0); return id;
}
static u32 open_file(Env& e, u32 l, Str name, u32, u32 sub, Ptr<u32> error) {
    std::string path = name.get(e); std::shared_ptr<Vfs::File> f;
    if (e.vfs.open(path, 1, f)) { // a program may go straight for Sony's own file
        std::string file = path.substr(path.find_last_of("/:") + 1);
        if (path.rfind("sa0:", 0) == 0) { for (char& c : file) c = char(std::tolower(u8(c))); Wanted w{}; w.language = language_of(file); return open_index(e, l, choose(e, w, false), error); }
        done(e, error, NOFILE); return 0;
    }
    auto b = std::make_shared<Bytes>(std::move(f->bytes)); if (f->f) { if (f->info.size > 64 << 20) { done(e, error, NOMEMORY); return 0; } b->resize(size_t(f->info.size)); if (fread(b->data(), 1, b->size(), f->f) != b->size()) { done(e, error, NOFILE); return 0; } }
    return open_bytes(e, l, b, sub, error);
}
static u32 open_memory(Env& e, u32 l, u32 p, u32 n, u32 sub, Ptr<u32> error) {
    if (!p || !n || n > 64 << 20) { done(e, error, ARG); return 0; }
    const u8* d = e.mem.host(p, n); return open_bytes(e, l, std::make_shared<Bytes>(d, d + n), sub, error);
}
static u32 new_lib(Env& e, u32 params, Ptr<u32> error) { if (!params) { done(e, error, ARG); return 0; } u32 id = F.id(); F.libs[id] = {}; done(e, error, 0); return id; }
static u32 done_lib(Env& e, u32 id) { if (!F.libs.erase(id)) return LIBID; std::erase_if(F.faces, [id](auto& x) { return x.second->lib == id; }); return 0; }
static u32 close_font(Env& e, u32 id) { return F.faces.erase(id) ? 0u : u32(LIBID); }

// ---- The two libraries' structures
static void text(Env& e, u32 p, const std::string& s) { char b[64]{}; std::memcpy(b, s.data(), std::min<size_t>(63, s.size())); std::memcpy(e.mem.host(p, 64), b, 64); }
static void pvf_style(Env& e, u32 p, const SystemFont& s) {
    std::memset(e.mem.host(p, 0xD8), 0, 0xD8); e.mem.write<float>(p, s.weight); const u16 v[6] = {s.family, s.style, 0, s.language, 1, u16(s.language == JAPANESE ? 1 : s.language == KOREAN ? 3 : 0)};
    for (u32 i = 0; i < 6; i++) e.mem.write<u16>(p + 4 + i * 2, v[i]);
    text(e, p + 0x10, s.name); text(e, p + 0x50, s.style_name); text(e, p + 0x90, s.file);
}
static void pgf_style(Env& e, u32 p, const SystemFont& s) {
    std::memset(e.mem.host(p, 0xA8), 0, 0xA8); const float n[5] = {10, 10, 128, 128, s.weight}; for (u32 i = 0; i < 5; i++) e.mem.write<float>(p + i * 4, n[i]);
    const u16 v[6] = {s.family, s.style, 0, s.language, 1, u16(s.language == JAPANESE ? 1 : s.language == KOREAN ? 3 : 0)}; for (u32 i = 0; i < 6; i++) e.mem.write<u16>(p + 0x14 + i * 2, v[i]);
    std::string f = s.file; if (size_t d = f.rfind(".pvf"); d != std::string::npos) f = f.substr(0, d) + ".pgf"; // it asked for the older kind
    text(e, p + 0x20, s.name); text(e, p + 0x60, f);
}
static Wanted wanted(Env& e, u32 p, bool pvf) {
    u32 at = pvf ? 4 : 0x14; auto s = [&](u32 a) { std::string r; for (u32 i = 0; i < 63; i++) { char c = char(e.mem.read<u8>(a + i)); if (!c) break; r += c; } return r; };
    Wanted w{pvf ? e.mem.read<float>(p) : 0.f, e.mem.read<u16>(p + at), e.mem.read<u16>(p + at + 2), e.mem.read<u16>(p + at + 6), s(p + (pvf ? 0x10 : 0x20)), s(p + (pvf ? 0x90 : 0x60))};
    if (size_t d = w.file.rfind(".pgf"); d != std::string::npos) w.file = w.file.substr(0, d) + ".pvf";
    return w;
}
template <bool PVF, bool EXACT> static u32 find(Env& e, u32 l, u32 style, Ptr<u32> error) {
    if (!lib(e, l)) { done(e, error, LIBID); return ~0u; }
    if (!style) { done(e, error, ARG); return ~0u; }
    int i = choose(e, wanted(e, style, PVF), EXACT); done(e, error, i < 0 && (!EXACT || PVF) ? NOFILE : 0); return u32(i);
}
template <bool PVF> static u32 font_list(Env& e, u32 l, u32 p, i32 n) { if (!lib(e, l)) return LIBID; for (i32 i = 0; i < n && size_t(i) < F.list.size(); i++) PVF ? pvf_style(e, p + u32(i) * 0xD8, F.list[size_t(i)]) : pgf_style(e, p + u32(i) * 0xA8, F.list[size_t(i)]); return 0; }
template <bool PVF> static u32 font_info(Env& e, u32 id, u32 p) {
    Face* f = face(e, id); if (!f) return LIBID;
    if (!p) return ARG;
    FontLib* l = lib(e, f->lib); if (!l) return LIBID;
    set_size(e, *f, *l); auto& m = f->ft->size->metrics; u32 n = PVF ? 0x130 : 0x108; std::memset(e.mem.host(p, n), 0, n);
    auto sx = [&](long v) { return i32(FT_MulFix(v, m.x_scale)); }; auto sy = [&](long v) { return i32(FT_MulFix(v, m.y_scale)); }; auto& b = f->ft->bbox;
    const i32 v[10] = {sx(b.xMax - b.xMin), sy(b.yMax - b.yMin), i32(m.ascender), i32(m.descender), sx(b.xMin), sy(b.yMax), sx(b.xMin), 0, i32(m.max_advance), i32(m.height)};
    for (u32 i = 0; i < 10; i++) { e.mem.write<i32>(p + i * 4, v[i]); e.mem.write<float>(p + 40 + i * 4, float(v[i]) / 64 * (PVF ? l->em : 1)); }
    if (PVF) { e.mem.write<u32>(p + 0x50, u32(f->ft->num_glyphs)); pvf_style(e, p + 0x54, f->about); }
    else { e.mem.write<u16>(p + 0x50, u16((v[0] + 63) >> 6)); e.mem.write<u16>(p + 0x52, u16((v[1] + 63) >> 6)); e.mem.write<u32>(p + 0x54, u32(f->ft->num_glyphs)); pgf_style(e, p + 0x5C, f->about); e.mem.write<u8>(p + 0x104, 4); }
    return 0;
}
template <bool PVF> static u32 char_info(Env& e, u32 id, u32 c, u32 p) {
    Face* f = face(e, id); if (!f) return LIBID;
    if (!p) return ARG;
    if (PVF) c &= 0xFFFF;
    u32 n = PVF ? 0x40 : 0x3C; std::memset(e.mem.host(p, n), 0, n); Glyph g; if (!load(e, *f, c, g)) return NOGLYPH;
    u32 at = p; auto put = [&](i32 v) { e.mem.write<i32>(at, v); at += 4; };
    put(i32(g.w)); put(i32(g.h)); if (PVF) put(i32(g.w)); put(g.left); put(g.top); for (i32 v : g.m) put(v);
    return 0;
}
static u32 image_rect(Env& e, u32 id, u32 c, Ptr<u32> r) { Face* f = face(e, id); if (!f) return LIBID; if (!r) return ARG; Glyph g; if (!load(e, *f, c & 0xFFFF, g)) return NOGLYPH; r.write(e, g.w | g.h << 16); return 0; }
template <bool PVF> static u32 image(Env& e, u32 id, u32 c, u32 p) { return draw(e, id, c & 0xFFFF, p, PVF, nullptr); }
template <bool PVF> static u32 image_clip(Env& e, u32 id, u32 c, u32 p, i32 x, i32 y, i32 w, i32 h) { const i32 k[4] = {x, y, w, h}; return draw(e, id, c & 0xFFFF, p, PVF, k); }
static u32 kerning(Env& e, u32 id, u32 a, u32 b, u32 p) {
    Face* f = face(e, id); if (!f) return LIBID;
    if (!p) return ARG;
    FontLib* l = lib(e, f->lib); if (!l) return LIBID;
    set_size(e, *f, *l); FT_Vector k{0, 0}; u32 i = FT_Get_Char_Index(f->ft, a & 0xFFFF), j = FT_Get_Char_Index(f->ft, b & 0xFFFF); if (i && j && FT_HAS_KERNING(f->ft)) FT_Get_Kerning(f->ft, i, j, FT_KERNING_UNFITTED, &k);
    e.mem.write<i32>(p, i32(k.x)); e.mem.write<i32>(p + 4, i32(k.y)); e.mem.write<float>(p + 8, float(k.x) / 64 * l->em); e.mem.write<float>(p + 12, float(k.y) / 64 * l->em); return 0;
}
template <bool ACROSS, bool TO_PIXELS> static float convert(Env& e, u32 id, Ptr<u32> error, float v) { FontLib* l = lib(e, id); done(e, error, l ? 0 : LIBID); if (!l) return 0; float r = ACROSS ? l->hres : l->vres; return TO_PIXELS ? v * r / 72 : v * 72 / r; }

void register_fonts(Hle& h) {
    const char *P = "ScePvf", *G = "ScePgf";
    h.add(P, "scePvfNewLib", new_lib); h.add(G, "sceFontNewLib", new_lib); h.add(P, "scePvfDoneLib", done_lib); h.add(G, "sceFontDoneLib", done_lib);
    h.add(P, "scePvfSetEM", +[](Env& e, u32 l, float v) -> u32 { auto* x = lib(e, l); if (!x) return LIBID; if (!(v > 0)) return ARG; x->em = v; return 0; });
    auto resolution = +[](Env& e, u32 l, float x, float y) -> u32 { auto* i = lib(e, l); if (!i) return LIBID; if (!(x > 0) || !(y > 0)) return ARG; i->hres = x; i->vres = y; return 0; };
    h.add(P, "scePvfSetResolution", resolution); h.add(G, "sceFontSetResolution", resolution);
    auto alt = +[](Env& e, u32 l, u32 c) -> u32 { auto* i = lib(e, l); if (!i) return LIBID; i->alt = c & 0xFFFF; return 0; };
    h.add(P, "scePvfSetAltCharacterCode", alt); h.add(G, "sceFontSetAltCharacterCode", alt);
    auto count = +[](Env& e, u32 l, Ptr<u32> error) -> u32 { bool ok = lib(e, l); done(e, error, ok ? 0 : LIBID); return ok ? u32(F.list.size()) : 0; };
    h.add(P, "scePvfGetNumFontList", count); h.add(G, "sceFontGetNumFontList", count);
    h.add(P, "scePvfGetFontList", font_list<true>); h.add(G, "sceFontGetFontList", font_list<false>);
    h.add(P, "scePvfFindOptimumFont", find<true, false>); h.add(P, "scePvfFindFont", find<true, true>); h.add(G, "sceFontFindOptimumFont", find<false, false>); h.add(G, "sceFontFindFont", find<false, true>);
    h.add(P, "scePvfGetFontInfoByIndexNumber", +[](Env& e, u32 l, u32 p, u32 i) -> u32 { if (!lib(e, l)) return LIBID; if (i >= F.list.size() || !p) return ARG; pvf_style(e, p, F.list[i]); return 0; });
    h.add(G, "sceFontGetFontInfoByIndexNumber", +[](Env& e, u32 l, u32 p, u32, u32 i) -> u32 { if (!lib(e, l)) return LIBID; if (i >= F.list.size() || !p) return ARG; pgf_style(e, p, F.list[i]); return 0; });
    auto open = +[](Env& e, u32 l, i32 i, u32, Ptr<u32> error) { return open_index(e, l, i, error); };
    h.add(P, "scePvfOpen", open); h.add(G, "sceFontOpen", open);
    auto file = +[](Env& e, u32 l, Str n, u32 mode, Ptr<u32> error) { return open_file(e, l, n, mode, 0, error); };
    h.add(P, "scePvfOpenUserFile", file); h.add(G, "sceFontOpenUserFile", file); h.add(P, "scePvfOpenUserFileWithSubfontIndex", open_file);
    auto memory = +[](Env& e, u32 l, u32 p, u32 n, Ptr<u32> error) { return open_memory(e, l, p, n, 0, error); };
    h.add(P, "scePvfOpenUserMemory", memory); h.add(G, "sceFontOpenUserMemory", memory); h.add(P, "scePvfOpenUserMemoryWithSubfontIndex", open_memory);
    h.add(P, "scePvfOpenDefaultLatinFontOnSharedMemory", +[](Env& e, u32 l, Ptr<u32> error) { Wanted w{}; w.language = LATIN; return open_index(e, l, choose(e, w, false), error); });
    h.add(P, "scePvfOpenDefaultJapaneseFontOnSharedMemory", +[](Env& e, u32 l, Ptr<u32> error) { Wanted w{}; w.language = JAPANESE; return open_index(e, l, choose(e, w, false), error); });
    h.add(P, "scePvfClose", close_font); h.add(G, "sceFontClose", close_font);
    h.add(P, "scePvfFlush", +[](Env&, u32) { return 0u; }); h.add(G, "sceFontFlush", +[](Env&, u32) { return 0u; });
    h.add(P, "scePvfSetCharSize", +[](Env& e, u32 id, float x, float y) -> u32 { Face* f = face(e, id); if (!f) return LIBID; if (!(x > 0) || !(y > 0)) return ARG; f->h = x; f->v = y; return 0; });
    h.add(P, "scePvfSetEmboldenRate", +[](Env& e, u32 id, float v) -> u32 { Face* f = face(e, id); if (!f) return LIBID; if (!(v >= -20 && v <= 40)) return ARG; f->embolden = v; return 0; });
    h.add(P, "scePvfSetSkewValue", +[](Env& e, u32 id, float x, float y) -> u32 { Face* f = face(e, id); if (!f) return LIBID; if (!(x >= -30 && x <= 30 && y >= -30 && y <= 30)) return ARG; f->skew_x = x; f->skew_y = y; return 0; });
    h.add(P, "scePvfIsElement", +[](Env& e, u32 id, u32 c) -> u32 { Face* f = face(e, id); return f && FT_Get_Char_Index(f->ft, c & 0xFFFF); });
    h.add(P, "scePvfGetFontInfo", font_info<true>); h.add(G, "sceFontGetFontInfo", font_info<false>);
    h.add(P, "scePvfGetCharInfo", char_info<true>); h.add(G, "sceFontGetCharInfo", char_info<false>);
    h.add(P, "scePvfGetCharImageRect", image_rect); h.add(G, "sceFontGetCharImageRect", image_rect);
    h.add(P, "scePvfGetCharGlyphImage", image<true>); h.add(G, "sceFontGetCharGlyphImage", image<false>);
    h.add(P, "scePvfGetCharGlyphImage_Clip", image_clip<true>); h.add(G, "sceFontGetCharGlyphImage_Clip", image_clip<false>);
    h.add(P, "scePvfGetKerningInfo", kerning);
    h.add(P, "scePvfPixelToPointH", convert<true, false>); h.add(P, "scePvfPixelToPointV", convert<false, false>); h.add(P, "scePvfPointToPixelH", convert<true, true>); h.add(P, "scePvfPointToPixelV", convert<false, true>);
    h.add(G, "sceFontPixelToPointH", convert<true, false>); h.add(G, "sceFontPixelToPointV", convert<false, false>); h.add(G, "sceFontPointToPixelH", convert<true, true>); h.add(G, "sceFontPointToPixelV", convert<false, true>);
}
