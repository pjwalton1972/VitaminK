// SPDX-License-Identifier: GPL-3.0-or-later
// ScePvf and ScePgf, the two font libraries. ScePvf's fonts are outlines, drawn with FreeType; ScePgf's are Sony's older
// kind (src/pgf). They're the user's own, from their Vita (sa0:data/font), or else whatever this device has that's
// nearest. What each font's called and how it's measured is as a real Vita has it (tests/text).
#include "hle.h"
#include "../pgf.h"
#include <algorithm>
#include <cmath>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_BITMAP_H
#include FT_TRUETYPE_TABLES_H
#include FT_FONT_FORMATS_H
extern "C" const FT_Raster_Funcs freetype_248_raster; // (see CMakeLists.txt)
namespace fs = std::filesystem;

static constexpr u32 NOMEMORY = 0x80460001, LIBID = 0x80460002, ARG = 0x80460003, NOFILE = 0x80460004, CANTOPEN = 0x80460005, BADDATA = 0x8046000B, NOSUPPORT = 0x8046000E, NOGLYPH = 0x8046000F;
enum : u16 { ANY = 0, JAPANESE = 1, LATIN = 2, KOREAN = 3, CHINESE = 4 };

struct SystemFont { std::string path, file, name; int index = 0; u16 language = 0, family = 1, style = 1, country = 1; float size = 10.125f; bool pgf = false, slant = false; }; // slant: it needs leaning over
struct Face {                                    // an open font: one or the other
    FT_Face ft = nullptr; std::shared_ptr<Pgf> pgf; std::shared_ptr<Bytes> bytes; SystemFont about; u32 lib = 0;
    Bytes tops; float h = 0, v = 0, embolden = 0, skew_x = 0, skew_y = 0;
    ~Face() { if (ft) FT_Done_Face(ft); }
};
struct FontLib { float hres = 128, vres = 128; u32 alt = '_'; bool pgf = false; float em = 0; };
struct Fonts {
    FT_Library ft = nullptr; std::vector<SystemFont> outlines, older;
    std::map<u32, FontLib> libs; std::map<u32, std::unique_ptr<Face>> faces; u32 next = 0x10000;
    ~Fonts() { faces.clear(); if (ft) FT_Done_FreeType(ft); }
    u32 id() { return next += 16; }
};

// The fonts that a real Vita lists, in its order. (There are others in the folder, for its own use.)
struct Known { const char* file; u16 family, style, language, country; float size; const char* name; };
static const Known OUTLINES[] = {
    {"jpn0", 1, 1, 1, 1, 0, ""}, {"jpn1", 2, 1, 1, 1, 0, ""}, {"jpn2", 1, 5, 1, 1, 0, ""}, {"jpn3", 2, 5, 1, 1, 0, ""},
    {"ltn0", 1, 1, 2, 1, 0, ""}, {"ltn1", 2, 1, 2, 1, 0, ""}, {"ltn2", 1, 2, 2, 1, 0, ""}, {"ltn3", 2, 2, 2, 1, 0, ""}, {"ltn4", 1, 5, 2, 1, 0, ""}, {"ltn5", 2, 5, 2, 1, 0, ""}, {"ltn6", 1, 6, 2, 1, 0, ""}, {"ltn7", 2, 6, 2, 1, 0, ""},
    {"kr0", 1, 1, 3, 3, 0, ""}, {"kr1", 2, 1, 3, 3, 0, ""}, {"kr2", 1, 5, 3, 3, 0, ""}, {"kr3", 2, 5, 3, 3, 0, ""}, {"cn0", 1, 1, 4, 1, 0, ""}, {"cn1", 2, 1, 4, 1, 0, ""}};
#define SANS "FTT-NewRodin Pro Latin"
#define SERIF "FTT-Matisse Pro Latin"
static const Known OLDER[] = {{"jpn0", 1, 103, 1, 1, 10.125f, "FTT-NewRodin Pro DB"},
    {"ltn0", 1, 1, 2, 1, 10.125f, SANS}, {"ltn1", 2, 1, 2, 1, 10.125f, SERIF}, {"ltn2", 1, 2, 2, 1, 10.125f, SANS}, {"ltn3", 2, 2, 2, 1, 10.125f, SERIF}, {"ltn4", 1, 5, 2, 1, 10.125f, SANS}, {"ltn5", 2, 5, 2, 1, 10.125f, SERIF}, {"ltn6", 1, 6, 2, 1, 10.125f, SANS}, {"ltn7", 2, 6, 2, 1, 10.125f, SERIF},
    {"ltn8", 1, 1, 2, 1, 7, SANS}, {"ltn9", 2, 1, 2, 1, 7, SERIF}, {"ltn10", 1, 2, 2, 1, 7, SANS}, {"ltn11", 2, 2, 2, 1, 7, SERIF}, {"ltn12", 1, 5, 2, 1, 7, SANS}, {"ltn13", 2, 5, 2, 1, 7, SERIF}, {"ltn14", 1, 6, 2, 1, 7, SANS}, {"ltn15", 2, 6, 2, 1, 7, SERIF},
    {"kr0", 1, 1, 3, 3, 10.125f, "AsiaNHH(512Johab)"}};
static std::shared_ptr<Bytes> whole_file(const std::string& path) { std::error_code x; u64 n = fs::file_size(path, x); if (x || !n || n > 64 << 20) return nullptr; auto b = std::make_shared<Bytes>(size_t(n)); FILE* f = fopen(path.c_str(), "rb"); if (!f) return nullptr; size_t got = fread(b->data(), 1, b->size(), f); fclose(f); return got == n ? b : nullptr; }

static u16 language_of(const std::string& file) { // Sony names them for it: ltn0, jpn0, kr0, cn0
    auto is = [&](const char* p) { return file.rfind(p, 0) == 0; };
    return is("jpn") ? JAPANESE : is("kr") ? KOREAN : is("cn") ? CHINESE : LATIN;
}
static Fonts& fonts(Env& e) {
    if (e.fonts) return *static_cast<Fonts*>(e.fonts.get());
    auto f = std::make_shared<Fonts>(); if (FT_Init_FreeType(&f->ft)) throw Error("the font engine wouldn't start");
    auto works = [&](const std::string& p, int index) { FT_Face t; if (FT_New_Face(f->ft, p.c_str(), index, &t)) return false; bool ok = FT_IS_SCALABLE(t); FT_Done_Face(t); return ok; };
    auto entry = [](const Known& k, const char* ext) { SystemFont s; s.file = std::string(k.file) + ext; s.name = k.name; s.language = k.language; s.family = k.family; s.style = k.style; s.country = k.country; if (k.size > 0) s.size = k.size; return s; };
    std::error_code x; std::map<std::string, std::string> mine; // whatever their case
    if (!e.vfs.data.empty()) for (const char* d : {"pvf", "pgf"}) for (auto& i : fs::directory_iterator(e.vfs.data / "sa0/data/font" / d, x)) { std::string n = i.path().filename().string(); for (char& c : n) c = char(std::tolower(u8(c))); mine[n] = i.path().string(); }
    for (auto& k : OUTLINES) { SystemFont s = entry(k, ".pvf"); auto m = mine.find(s.file); if (m != mine.end() && works(m->second, 0)) { s.path = m->second; f->outlines.push_back(s); } }
    for (auto& k : OLDER) { SystemFont s = entry(k, ".pgf"); auto m = mine.find(s.file); if (m == mine.end()) continue; if (auto b = whole_file(m->second)) try { Pgf check(b); s.path = m->second; s.pgf = true; f->older.push_back(s); } catch (const Error&) {} }
    size_t own = f->outlines.size(), old = f->older.size();
    // What else could do, for a language and a weight: the user's outline fonts, or this device's
    struct Place { const char* path; int index; }; static const std::vector<Place> P[5] = {{},
        {{"/system/fonts/NotoSansCJK-Regular.ttc", 0}, {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 0}, {"/usr/share/fonts/truetype/fonts-japanese-gothic.ttf", 0}},
        {{"/system/fonts/Roboto-Regular.ttf", 0}, {"/system/fonts/DroidSans.ttf", 0}, {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", 0}, {"/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", 0}},
        {{"/system/fonts/NotoSansCJK-Regular.ttc", 1}, {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 1}}, {{"/system/fonts/NotoSansCJK-Regular.ttc", 2}, {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 2}}};
    static const std::vector<Place> BOLD = {{"/system/fonts/Roboto-Bold.ttf", 0}, {"/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", 0}, {"/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf", 0}};
    auto stand_in = [&](SystemFont& s) {
        const SystemFont* b = nullptr; for (size_t i = 0; i < own; i++) { auto& o = f->outlines[i]; if (o.language == s.language && (!b || (o.family == s.family && o.style == s.style))) b = &o; }
        if (b) { s.path = b->path; return true; }
        s.slant = s.style == 2 || s.style == 6; std::vector<Place> all; if (s.language == LATIN && s.style >= 5) all = BOLD;
        all.insert(all.end(), P[s.language].begin(), P[s.language].end()); for (auto& p : all) if (works(p.path, p.index)) { s.path = p.path; s.index = p.index; return true; }
        return false; };
    if (!old) for (auto& k : OLDER) { SystemFont s = entry(k, ".pgf"); if (stand_in(s)) f->older.push_back(s); }
    if (!own) for (auto& k : OUTLINES) { SystemFont s = entry(k, ".pvf"); if (stand_in(s)) f->outlines.push_back(s); }
    if (f->outlines.empty() && f->older.empty()) e.problem("There are no fonts for this program's text. Fonts copied from a Vita would do it.");
    logf(Log::Info, "fonts: %zu and %zu older ones from a Vita, of %zu and %zu", own, old, f->outlines.size(), f->older.size());
    e.fonts = f; return *f;
}
#define F fonts(e)
static FontLib* lib(Env& e, u32 id) { auto it = F.libs.find(id); return it == F.libs.end() ? nullptr : &it->second; }
static std::vector<SystemFont>& list(Env& e, u32 id) { FontLib* l = lib(e, id); return l && l->pgf ? F.older : F.outlines; }
static Face* face(Env& e, u32 id) { auto it = F.faces.find(id); return it == F.faces.end() ? nullptr : it->second.get(); }
static void done(Env& e, Ptr<u32> error, u32 v) { if (error) error.write(e, v); }

// ---- Sizes and glyphs
static void set_size(Env& e, Face& f, FontLib& l) {
    (void)e; auto fixed = [](float v) { return FT_F26Dot6(std::clamp(v, 0.5f, 1000.f) * 64); }; auto dpi = [](float v) { return FT_UInt(std::clamp(v, 1.f, 2000.f)); }; // (cut down, not rounded)
    FT_Set_Char_Size(f.ft, fixed(f.h), fixed(f.v), dpi(l.hres), dpi(l.vres));
}
struct Glyph { FT_Face ft = nullptr; Pgf::Glyph old; u32 w = 0, h = 0; i32 left = 0, top = 0, m[10]{}; }; // metrics in the order of the Vita's structures, 1/64ths of a pixel
// Leaves the outline in ft->glyph, sized and styled.
static bool load(Env& e, Face& f, u32 c, Glyph& g, bool measure = true) {
    FontLib* l = lib(e, f.lib); if (!l) return false;
    if (f.pgf) { if (f.pgf->glyph(c, g.old) || f.pgf->glyph(l->alt, g.old)) { g.w = g.old.w; g.h = g.old.h; g.left = g.old.left; g.top = g.old.top; std::copy(g.old.m, g.old.m + 10, g.m); } return true; } // (no such letter: a blank, and no error)
    FT_Face t = f.ft; u32 i = FT_Get_Char_Index(t, c); set_size(e, f, *l);
    if (!i) i = FT_Get_Char_Index(t, l->alt);
    FT_Glyph_Metrics whole{}; const char* kind = FT_Get_X11_Font_Format(t); bool cff = kind && !std::strcmp(kind, "CFF"), tt = kind && !std::strcmp(kind, "TrueType");
    if (i && tt && measure) { if (FT_Load_Glyph(t, i, FT_LOAD_NO_SCALE)) return false; whole = t->glyph->metrics; } // in the font's own units
    if (!i || FT_Load_Glyph(t, i, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP)) return false;
    FT_GlyphSlot s = t->glyph; FT_Outline* o = &s->outline; const FT_Pos top_was = s->metrics.horiBearingY;
    if (s->format != FT_GLYPH_FORMAT_OUTLINE) return false;
    if (f.embolden) FT_Outline_Embolden(o, FT_Pos(f.embolden * float(t->size->metrics.y_ppem) * 64 / 1000));
    float lean = f.skew_x + (f.about.slant ? 12.f : 0.f);
    if (lean != 0 || f.skew_y != 0) { FT_Matrix m{0x10000, FT_Fixed(std::tan(lean * 3.14159265f / 180) * 65536), FT_Fixed(std::tan(f.skew_y * 3.14159265f / 180) * 65536), 0x10000}; FT_Outline_Transform(o, &m); }
    g.ft = t; if (!measure) return true;
    FT_BBox b; FT_Outline_Get_CBox(o, &b); if (!o->n_points) b = {0, 0, 0, 0};
    i32 x0 = i32(b.xMin >> 6), x1 = i32((b.xMax + 63) >> 6), y0 = i32(b.yMin >> 6), y1 = i32((b.yMax + 63) >> 6);
    g.w = u32(x1 - x0); g.h = u32(y1 - y0); g.left = x0; g.top = y1;
    const i32 m[10] = {i32(b.xMax - b.xMin), i32(b.yMax - b.yMin), i32(b.yMax), i32(b.yMin), i32(b.xMin), i32(b.yMax), i32(s->metrics.vertBearingX), i32(s->metrics.vertBearingY), i32(s->metrics.horiAdvance), i32(s->metrics.vertAdvance)};
    std::copy(m, m + 10, g.m);
    // How far down it starts in vertical writing, straight from the font. A slip of Sony's, which their Japanese fonts show: for that kind it's left in the font's own units.
    if (FT_HAS_VERTICAL(t)) {
        if (f.tops.empty()) { FT_ULong n = 0; if (!FT_Load_Sfnt_Table(t, FT_MAKE_TAG('v', 'm', 't', 'x'), 0, nullptr, &n)) { f.tops.resize(n); FT_Load_Sfnt_Table(t, FT_MAKE_TAG('v', 'm', 't', 'x'), 0, f.tops.data(), &n); } }
        auto* vh = static_cast<TT_VertHeader*>(FT_Get_Sfnt_Table(t, FT_SFNT_VHEA)); u32 k = vh ? vh->number_Of_VMetrics : 0; size_t at = i < k ? i * 4 + 2 : k * 4 + (i - k) * 2;
        if (at + 2 <= f.tops.size()) { i32 top = i16(f.tops[at] << 8 | f.tops[at + 1]); g.m[7] = cff ? top : i32(FT_MulFix(top, t->size->metrics.y_scale)); if (tt) whole.vertBearingY = top; }
    }
    if (tt) { // FreeType 2.4.8's spacing: later ones round it to whole pixels. It turned the vertical figures to 64ths and back again, which shows.
        const FT_Fixed xs = t->size->metrics.x_scale, ys = t->size->metrics.y_scale; g.m[8] = i32(FT_MulFix(whole.horiAdvance, xs)); g.m[6] = i32(s->metrics.horiBearingX) - g.m[8] / 2;
        if (FT_HAS_VERTICAL(t) && ys) { FT_Pos from = whole.horiBearingY + whole.vertBearingY, a = FT_MulFix(from, ys), b = FT_MulFix(from - whole.vertAdvance, ys); g.m[7] = i32(FT_MulFix(i16(FT_DivFix(a - top_was, ys)), ys)); g.m[9] = a <= b ? 0 : i32(FT_MulFix(u16(FT_DivFix(a - b, ys)), ys)); }
    }
    return true;
}
// The outline as Sony's library shades it: its FreeType is 2.4.8, and later ones differ a little along slopes and curves.
struct Shaded { std::vector<u8> dots; i32 w = 0, h = 0, left = 0, top = 0; };
static bool shade(FT_Outline& o, Shaded& s) {
    FT_BBox b; FT_Outline_Get_CBox(&o, &b); if (!o.n_points) return true;
    i64 x0 = b.xMin >> 6, x1 = (b.xMax + 63) >> 6, y0 = b.yMin >> 6, y1 = (b.yMax + 63) >> 6; if (x1 - x0 > 4100 || y1 - y0 > 4100) return false;
    s.w = i32(x1 - x0); s.h = i32(y1 - y0); s.left = i32(x0); s.top = i32(y1); s.dots.assign(size_t(s.w) * size_t(s.h), 0); if (s.dots.empty()) return true;
    FT_Outline_Translate(&o, -x0 * 64, -y0 * 64);
    alignas(16) static thread_local char pool[0x10000]; FT_Raster raster = nullptr; if (freetype_248_raster.raster_new(nullptr, &raster)) return false;
    freetype_248_raster.raster_reset(raster, reinterpret_cast<unsigned char*>(pool), sizeof pool);
    FT_Bitmap map{}; map.rows = unsigned(s.h); map.width = unsigned(s.w); map.pitch = s.w; map.buffer = s.dots.data(); map.num_grays = 256; map.pixel_mode = FT_PIXEL_MODE_GRAY;
    FT_Raster_Params p{}; p.target = &map; p.source = &o; p.flags = FT_RASTER_FLAG_AA; return !freetype_248_raster.raster_render(raster, &p);
}
static u32 bits_of(u32 format) { switch (format) { case 0: case 1: return 4; case 2: return 8; case 3: return 24; case 4: return 32; default: return 0; } }
// Draws into the program's own picture. `origin`: the position given is the pen's, on the baseline (ScePvf), rather than the corner of the glyph's box (ScePgf).
static u32 draw(Env& e, u32 id, u32 c, u32 image, bool origin, const i32* clip) {
    Face* f = face(e, id); if (!f) return LIBID;
    if (!image) return ARG;
    u32 format = e.mem.read<u32>(image), w = e.mem.read<u16>(image + 12), h = e.mem.read<u16>(image + 14), pitch = e.mem.read<u16>(image + 16), to = e.mem.read<u32>(image + 20), bits = bits_of(format);
    i32 x = e.mem.read<i32>(image + 4), y = e.mem.read<i32>(image + 8);
    if (!bits || !to || (!lib(e, f->lib)->pgf && format != 0 && format != 2)) return ARG; // ScePvf has only those two
    if (w * bits > pitch * 8) w = pitch * 8 / bits;
    Glyph g; if (!load(e, *f, c, g)) return NOGLYPH;
    if (!w || !h || !g.w || !g.h) return 0;
    if (g.w > 4096 || g.h > 4096) return NOMEMORY; // (no picture is bigger)
    u8* p = e.mem.host(to, pitch * h); i32 cx0 = 0, cy0 = 0, cx1 = i32(w), cy1 = i32(h); if (clip) { cx0 = std::max(cx0, clip[0]); cy0 = std::max(cy0, clip[1]); cx1 = i32(std::min<i64>(cx1, i64(clip[0]) + clip[2])); cy1 = i32(std::min<i64>(cy1, i64(clip[1]) + clip[3])); }
    auto mix = [](u32 old, u32 v, u32 most) { return u8(std::min(old + v, most)); }; // where letters overlap they add up
    auto dot = [&](i32 dx, i32 dy, u8 v) {
        if (!v || dx < cx0 || dy < cy0 || dx >= cx1 || dy >= cy1) return;
        u8* row = p + size_t(dy) * pitch;
        if (bits == 4) { u8& b = row[dx / 2]; bool high = (dx & 1) != (format == 1); u8 old = high ? b >> 4 : b & 15, now = mix(old, v >> 4, 15); b = high ? u8((b & 15) | now << 4) : u8((b & 0xF0) | now); }
        else for (u32 k = 0; k < bits / 8; k++) { u8& b = row[dx * i32(bits) / 8 + i32(k)]; b = mix(b, v, 255); } };
    if (f->pgf) {
        i32 x0 = (x >> 6) + (origin ? g.left : 0), y0 = (y >> 6) - (origin ? g.top : 0);
        f->pgf->draw(g.old, [&](i32 q, i32 r, u8 v) { dot(x0 + q, y0 + r, u8(v * 17)); });
        return 0; }
    if (!origin) { x -= g.left * 64; y += g.top * 64; }
    Shaded a; if (!shade(g.ft->glyph->outline, a)) return NOGLYPH;
    // Between two pixels, Sony's library shares the letter's dots out between them, as here. Between two rows, it's the upper one.
    i32 x0 = (x >> 6) + a.left, y0 = (y >> 6) - a.top; u32 part = u32(x & 63);
    for (i32 r = 0; r < a.h; r++) {
        const u8* from = a.dots.data() + size_t(r) * size_t(a.w); u32 carried = 0;
        for (i32 q = 0; q <= a.w; q++) { u32 v = q < a.w ? from[q] : 0; if (bits == 4) v = (v + 8) / 17; // (to the nearest of its 16 shades, before sharing)
            u32 on = v * part / 64, now = v - on + carried; carried = on; dot(x0 + q, y0 + r, u8(bits == 4 ? now * 17 : now)); } }
    return 0;
}

// ---- Choosing and opening
struct Wanted { u16 family = 0, style = 0, language = 0, country = 0; std::string name, file; float h = 0, v = 0, weight = 0; };
// Exactly as Sony's libpgf chooses, which was asked 27,000 times. Everything that's asked for has to match, and of those the nearest in
// size is best; failing that, the language alone; failing that, the first font there is. Outline fonts are taken to be the same, but for ties.
static int choose(Env& e, u32 lib_id, const Wanted& w, bool exact) {
    auto& all = list(e, lib_id); bool last = lib(e, lib_id)->pgf, sized = w.h != 0 || w.v != 0; int best = -1; float off = 0;
    auto speaks = [&](const SystemFont& s) { return !w.language || w.language == s.language; };
    if (!exact && !sized && !w.family && !w.style && !w.language && !w.country && w.name.empty() && w.file.empty() && w.weight == 0) return all.empty() ? -1 : 0;
    for (size_t i = 0; i < all.size(); i++) {
        auto& s = all[i];
        if (!speaks(s) || (w.family && w.family != s.family) || (w.style && w.style != s.style) || (w.country && w.country != s.country) || w.weight != 0 || (!w.name.empty() && w.name != s.name) || (!w.file.empty() && w.file != s.file)) continue; // (they all say that they weigh 0)
        if (exact) { if (sized && w.h != s.size) continue; return int(i); }
        float d = sized ? std::fabs(w.h - s.size) : 0;
        if (best < 0 || (sized ? d < off : last)) { best = int(i); off = d; }
    }
    if (exact || best >= 0) return best;
    if (w.language) for (size_t i = 0; i < all.size(); i++) if (speaks(all[i]) && (best < 0 || last)) best = int(i);
    return best >= 0 ? best : all.empty() ? -1 : 0;
}
static void open_font(Env& e, Face& f) { // from f.bytes
    if (f.bytes->size() > 8 && !std::memcmp(f.bytes->data() + 4, "PGF0", 4)) { f.pgf = std::make_shared<Pgf>(f.bytes); f.h = f.pgf->h; f.v = f.pgf->v; }
    else if (FT_New_Memory_Face(F.ft, f.bytes->data(), FT_Long(f.bytes->size()), f.about.index, &f.ft)) { f.ft = nullptr; throw Error("not a font"); }
}
static u32 open_index(Env& e, u32 lib_id, int index, Ptr<u32> error) {
    if (!lib(e, lib_id)) { done(e, error, LIBID); return 0; }
    auto& all = list(e, lib_id); if (index < 0 || size_t(index) >= all.size()) { done(e, error, ARG); return 0; }
    auto f = std::make_unique<Face>(); f->about = all[size_t(index)]; f->lib = lib_id; f->h = f->v = f->about.size;
    if (f->about.pgf) { f->bytes = whole_file(f->about.path); if (!f->bytes) { done(e, error, CANTOPEN); return 0; } try { open_font(e, *f); } catch (const Error&) { done(e, error, BADDATA); return 0; } }
    else if (FT_New_Face(F.ft, f->about.path.c_str(), f->about.index, &f->ft)) { f->ft = nullptr; done(e, error, CANTOPEN); return 0; }
    u32 id = F.id(); F.faces[id] = std::move(f); done(e, error, 0); return id;
}
static u32 open_bytes(Env& e, u32 lib_id, std::shared_ptr<Bytes> b, u32 sub, Ptr<u32> error, const std::string& file = "") {
    if (!lib(e, lib_id)) { done(e, error, LIBID); return 0; }
    auto f = std::make_unique<Face>(); f->bytes = b; f->lib = lib_id; f->h = f->v = 10.125f; f->about.index = int(sub); f->about.file = file; f->about.language = LATIN;
    try { open_font(e, *f); } catch (const Error&) { done(e, error, BADDATA); return 0; }
    if (f->ft && !FT_IS_SCALABLE(f->ft)) { done(e, error, NOSUPPORT); return 0; }
    if (f->pgf) { f->about.name = f->pgf->name; f->about.size = f->pgf->h; }
    u32 id = F.id(); F.faces[id] = std::move(f); done(e, error, 0); return id;
}
static u32 open_file(Env& e, u32 l, Str name, u32, u32 sub, Ptr<u32> error) {
    std::string path = name.get(e); std::shared_ptr<Vfs::File> f;
    if (e.vfs.open(path, 1, f)) { // a program may go straight for Sony's own file
        std::string file = path.substr(path.find_last_of("/:") + 1);
        if (path.rfind("sa0:", 0) == 0) { for (char& c : file) c = char(std::tolower(u8(c))); if (!lib(e, l)) { done(e, error, LIBID); return 0; } Wanted w{}; w.language = language_of(file); return open_index(e, l, choose(e, l, w, false), error); }
        done(e, error, CANTOPEN); return 0;
    }
    auto b = std::make_shared<Bytes>(std::move(f->bytes)); if (f->f) { if (f->info.size > 64 << 20) { done(e, error, NOMEMORY); return 0; } b->resize(size_t(f->info.size)); if (fread(b->data(), 1, b->size(), f->f) != b->size()) { done(e, error, NOFILE); return 0; } }
    return open_bytes(e, l, b, sub, error);
}
static u32 open_memory(Env& e, u32 l, u32 p, u32 n, u32 sub, Ptr<u32> error) {
    if (!p || !n || n > 64 << 20) { done(e, error, ARG); return 0; }
    const u8* d = e.mem.host(p, n); return open_bytes(e, l, std::make_shared<Bytes>(d, d + n), sub, error);
}
template <bool OLDER_KIND> static u32 new_lib(Env& e, u32 params, Ptr<u32> error) { if (!params) { done(e, error, ARG); return 0; } u32 id = F.id(); F.libs[id].pgf = OLDER_KIND; done(e, error, 0); return id; }
static u32 done_lib(Env& e, u32 id) { if (!F.libs.erase(id)) return LIBID; std::erase_if(F.faces, [id](auto& x) { return x.second->lib == id; }); return 0; }
static u32 close_font(Env& e, u32 id) { return F.faces.erase(id) ? 0u : u32(LIBID); }

// ---- The two libraries' structures
static void text(Env& e, u32 p, const std::string& s) { char b[64]{}; std::memcpy(b, s.data(), std::min<size_t>(63, s.size())); std::memcpy(e.mem.host(p, 64), b, 64); }
// ScePvf leaves its fonts' names and weights empty.
static void pvf_style(Env& e, u32 p, const SystemFont& s) {
    std::memset(e.mem.host(p, 0xD8), 0, 0xD8); const u16 v[6] = {s.family, s.style, 0, s.language, 0, s.country}; for (u32 i = 0; i < 6; i++) e.mem.write<u16>(p + 4 + i * 2, v[i]);
    text(e, p + 0x90, s.file);
}
static void pgf_style(Env& e, u32 p, const SystemFont& s) {
    std::memset(e.mem.host(p, 0xA8), 0, 0xA8); const float n[5] = {s.size, s.size, 128, 128, 0}; for (u32 i = 0; i < 5; i++) e.mem.write<float>(p + i * 4, n[i]);
    const u16 v[6] = {s.family, s.style, 0, s.language, 0, s.country}; for (u32 i = 0; i < 6; i++) e.mem.write<u16>(p + 0x14 + i * 2, v[i]);
    text(e, p + 0x20, s.name); text(e, p + 0x60, s.file);
}
static Wanted wanted(Env& e, u32 p, bool pvf) {
    u32 at = pvf ? 4 : 0x14; auto s = [&](u32 a) { std::string r; for (u32 i = 0; i < 63; i++) { char c = char(e.mem.read<u8>(a + i)); if (!c) break; r += c; } return r; };
    Wanted w; w.family = e.mem.read<u16>(p + at); w.style = e.mem.read<u16>(p + at + 2); w.language = e.mem.read<u16>(p + at + 6); w.country = e.mem.read<u16>(p + at + 10); w.name = s(p + (pvf ? 0x10 : 0x20)); w.file = s(p + (pvf ? 0x90 : 0x60)); w.weight = e.mem.read<float>(p + (pvf ? 0 : 16));
    if (!pvf) { w.h = e.mem.read<float>(p); w.v = e.mem.read<float>(p + 4); }
    return w;
}
template <bool PVF, bool EXACT> static u32 find(Env& e, u32 l, u32 style, Ptr<u32> error) {
    if (!lib(e, l)) { done(e, error, LIBID); return ~0u; }
    if (!style) { done(e, error, ARG); return ~0u; }
    int i = choose(e, l, wanted(e, style, PVF), EXACT); done(e, error, i < 0 && (!EXACT || PVF) ? NOFILE : 0); return u32(i);
}
template <bool PVF> static u32 font_list(Env& e, u32 l, u32 p, i32 n) { if (!lib(e, l)) return LIBID; auto& all = list(e, l); for (i32 i = 0; i < n && size_t(i) < all.size(); i++) PVF ? pvf_style(e, p + u32(i) * 0xD8, all[size_t(i)]) : pgf_style(e, p + u32(i) * 0xA8, all[size_t(i)]); return 0; }
template <bool PVF> static u32 font_info(Env& e, u32 id, u32 p) {
    Face* f = face(e, id); if (!f) return LIBID;
    if (!p) return ARG;
    FontLib* l = lib(e, f->lib); if (!l) return LIBID;
    const u32 n = PVF ? 0x130 : 0x108; std::memset(e.mem.host(p, n), 0, n); i32 v[10]{}; u32 count, wide = 0, high = 0;
    if (f->pgf) { std::copy(f->pgf->most, f->pgf->most + 10, v); count = f->pgf->count; wide = f->pgf->most_w; high = f->pgf->most_h; }
    else { // At the size of the program's em (the pixel's share of it), whatever size its letters are. Rounded away from the letters, and the first is left at nothing.
        set_size(e, *f, *l); const double unit = l->em > 0 ? 64.0 / l->em / f->ft->units_per_EM : 1e-9, across = PVF ? unit : f->ft->size->metrics.x_scale / 65536.0, down = PVF ? unit : f->ft->size->metrics.y_scale / 65536.0;
        auto* h = static_cast<TT_HoriHeader*>(FT_Get_Sfnt_Table(f->ft, FT_SFNT_HHEA)); auto* vh = static_cast<TT_VertHeader*>(FT_Get_Sfnt_Table(f->ft, FT_SFNT_VHEA));
        auto up = [](i64 x, double s) { return i32(std::clamp(std::ceil(double(x) * s), -1e9, 1e9)); }; count = u32(f->ft->num_glyphs);
        if (h) { v[1] = up(i64(h->Ascender) - h->Descender + h->Line_Gap, down); v[2] = up(h->Ascender, down); v[3] = -up(-h->Descender, down); v[8] = up(h->advance_Width_Max, across); v[9] = vh ? up(vh->advance_Height_Max, down) : v[1]; }
        if (!PVF) { auto& b = f->ft->bbox; v[0] = up(b.xMax - b.xMin, across); v[1] = up(b.yMax - b.yMin, down); v[4] = up(b.xMax, across); v[5] = up(b.yMax, down); wide = u32(v[0] + 63) >> 6; high = u32(v[1] + 63) >> 6; }
    }
    for (u32 i = 0; i < 10; i++) { e.mem.write<i32>(p + i * 4, v[i]); e.mem.write<float>(p + 40 + i * 4, float(v[i]) / 64); }
    if (PVF) { e.mem.write<u32>(p + 0x50, count); pvf_style(e, p + 0x54, f->about); }
    else { e.mem.write<u16>(p + 0x50, u16(wide)); e.mem.write<u16>(p + 0x52, u16(high)); e.mem.write<u32>(p + 0x54, count); pgf_style(e, p + 0x5C, f->about); e.mem.write<u8>(p + 0x104, 4); }
    return 0;
}
template <bool PVF> static u32 char_info(Env& e, u32 id, u32 c, u32 p) {
    Face* f = face(e, id); if (!f) return LIBID;
    if (!p) return ARG;
    if (PVF) c &= 0xFFFF;
    u32 n = PVF ? 0x40 : 0x3C; std::memset(e.mem.host(p, n), 0, n); Glyph g; if (!load(e, *f, c, g)) return NOGLYPH;
    u32 at = p; auto put = [&](i32 v) { e.mem.write<i32>(at, v); at += 4; };
    if (PVF) at += 20; else { put(i32(g.w)); put(i32(g.h)); put(g.left); put(g.top); } // (ScePvf leaves its picture's size at nothing)
    for (i32 v : g.m) put(v);
    return 0;
}
static u32 image_rect(Env& e, u32 id, u32 c, Ptr<u32> r) { Face* f = face(e, id); if (!f) return LIBID; if (!r) return ARG; Glyph g; if (!load(e, *f, c & 0xFFFF, g)) return NOGLYPH; r.write(e, g.w | g.h << 16); return 0; }
template <bool PVF> static u32 image(Env& e, u32 id, u32 c, u32 p) { return draw(e, id, c & 0xFFFF, p, PVF, nullptr); }
template <bool PVF> static u32 image_clip(Env& e, u32 id, u32 c, u32 p, i32 x, i32 y, i32 w, i32 h) { const i32 k[4] = {x, y, w, h}; return draw(e, id, c & 0xFFFF, p, PVF, k); }
static u32 kerning(Env& e, u32 id, u32 a, u32 b, u32 p) {
    Face* f = face(e, id); if (!f) return LIBID;
    if (!p) return ARG;
    FontLib* l = lib(e, f->lib); if (!l) return LIBID;
    if (f->pgf) { std::memset(e.mem.host(p, 16), 0, 16); return 0; }
    set_size(e, *f, *l); FT_Vector k{0, 0}; u32 i = FT_Get_Char_Index(f->ft, a & 0xFFFF), j = FT_Get_Char_Index(f->ft, b & 0xFFFF); if (i && j && FT_HAS_KERNING(f->ft)) FT_Get_Kerning(f->ft, i, j, FT_KERNING_UNFITTED, &k);
    e.mem.write<i32>(p, i32(k.x)); e.mem.write<i32>(p + 4, i32(k.y)); e.mem.write<float>(p + 8, float(k.x) / 64); e.mem.write<float>(p + 12, float(k.y) / 64); return 0;
}
template <bool ACROSS, bool TO_PIXELS> static float convert(Env& e, u32 id, Ptr<u32> error, float v) { FontLib* l = lib(e, id); done(e, error, l ? 0 : LIBID); if (!l) return 0; float r = ACROSS ? l->hres : l->vres; return TO_PIXELS ? v * r / 72 : v * 72 / r; }

void register_fonts(Hle& h) {
    const char *P = "ScePvf", *G = "ScePgf";
    h.add(P, "scePvfNewLib", new_lib<false>); h.add(G, "sceFontNewLib", new_lib<true>); h.add(P, "scePvfDoneLib", done_lib); h.add(G, "sceFontDoneLib", done_lib);
    h.add(P, "scePvfSetEM", +[](Env& e, u32 l, float v) -> u32 { FontLib* f = lib(e, l); if (!f) return LIBID; if (!(v > 0)) return ARG; f->em = v; return 0; });
    auto resolution = +[](Env& e, u32 l, float x, float y) -> u32 { auto* i = lib(e, l); if (!i) return LIBID; if (!(x > 0) || !(y > 0)) return ARG; i->hres = x; i->vres = y; return 0; };
    h.add(P, "scePvfSetResolution", resolution); h.add(G, "sceFontSetResolution", resolution);
    auto alt = +[](Env& e, u32 l, u32 c) -> u32 { auto* i = lib(e, l); if (!i) return LIBID; i->alt = c & 0xFFFF; return 0; };
    h.add(P, "scePvfSetAltCharacterCode", alt); h.add(G, "sceFontSetAltCharacterCode", alt);
    auto count = +[](Env& e, u32 l, Ptr<u32> error) -> u32 { bool ok = lib(e, l); done(e, error, ok ? 0 : LIBID); return ok ? u32(list(e, l).size()) : 0; };
    h.add(P, "scePvfGetNumFontList", count); h.add(G, "sceFontGetNumFontList", count);
    h.add(P, "scePvfGetFontList", font_list<true>); h.add(G, "sceFontGetFontList", font_list<false>);
    h.add(P, "scePvfFindOptimumFont", find<true, false>); h.add(P, "scePvfFindFont", find<true, true>); h.add(G, "sceFontFindOptimumFont", find<false, false>); h.add(G, "sceFontFindFont", find<false, true>);
    h.add(P, "scePvfGetFontInfoByIndexNumber", +[](Env& e, u32 l, u32 p, u32 i) -> u32 { if (!lib(e, l)) return LIBID; if (i >= list(e, l).size() || !p) return ARG; pvf_style(e, p, list(e, l)[i]); return 0; });
    h.add(G, "sceFontGetFontInfoByIndexNumber", +[](Env& e, u32 l, u32 p, u32, u32 i) -> u32 { if (!lib(e, l)) return LIBID; if (i >= list(e, l).size() || !p) return ARG; pgf_style(e, p, list(e, l)[i]); return 0; });
    auto open = +[](Env& e, u32 l, i32 i, u32, Ptr<u32> error) { return open_index(e, l, i, error); };
    h.add(P, "scePvfOpen", open); h.add(G, "sceFontOpen", open);
    auto file = +[](Env& e, u32 l, Str n, u32 mode, Ptr<u32> error) { return open_file(e, l, n, mode, 0, error); };
    h.add(P, "scePvfOpenUserFile", file); h.add(G, "sceFontOpenUserFile", file); h.add(P, "scePvfOpenUserFileWithSubfontIndex", open_file);
    auto memory = +[](Env& e, u32 l, u32 p, u32 n, Ptr<u32> error) { return open_memory(e, l, p, n, 0, error); };
    h.add(P, "scePvfOpenUserMemory", memory); h.add(G, "sceFontOpenUserMemory", memory); h.add(P, "scePvfOpenUserMemoryWithSubfontIndex", open_memory);
    h.add(P, "scePvfOpenDefaultLatinFontOnSharedMemory", +[](Env& e, u32 l, Ptr<u32> error) { if (!lib(e, l)) { done(e, error, LIBID); return 0u; } Wanted w{}; w.language = LATIN; return open_index(e, l, choose(e, l, w, false), error); });
    h.add(P, "scePvfOpenDefaultJapaneseFontOnSharedMemory", +[](Env& e, u32 l, Ptr<u32> error) { if (!lib(e, l)) { done(e, error, LIBID); return 0u; } Wanted w{}; w.language = JAPANESE; return open_index(e, l, choose(e, l, w, false), error); });
    h.add(P, "scePvfClose", close_font); h.add(G, "sceFontClose", close_font);
    h.add(P, "scePvfFlush", +[](Env&, u32) { return 0u; }); h.add(G, "sceFontFlush", +[](Env&, u32) { return 0u; });
    h.add(P, "scePvfSetCharSize", +[](Env& e, u32 id, float x, float y) -> u32 { Face* f = face(e, id); if (!f) return LIBID; if (!(x > 0) || !(y > 0)) return ARG; f->h = x; f->v = y; return 0; });
    h.add(P, "scePvfSetEmboldenRate", +[](Env& e, u32 id, float v) -> u32 { Face* f = face(e, id); if (!f) return LIBID; if (!(v >= -20 && v <= 40)) return ARG; f->embolden = v; return 0; });
    h.add(P, "scePvfSetSkewValue", +[](Env& e, u32 id, float x, float y) -> u32 { Face* f = face(e, id); if (!f) return LIBID; if (!(x >= -30 && x <= 30 && y >= -30 && y <= 30)) return ARG; f->skew_x = x; f->skew_y = y; return 0; });
    h.add(P, "scePvfIsElement", +[](Env& e, u32 id, u32 c) -> u32 { Face* f = face(e, id); Pgf::Glyph g; return f && (f->pgf ? f->pgf->glyph(c & 0xFFFF, g) : FT_Get_Char_Index(f->ft, c & 0xFFFF) != 0); });
    h.add(P, "scePvfGetFontInfo", font_info<true>); h.add(G, "sceFontGetFontInfo", font_info<false>);
    h.add(P, "scePvfGetCharInfo", char_info<true>); h.add(G, "sceFontGetCharInfo", char_info<false>);
    h.add(P, "scePvfGetCharImageRect", image_rect); h.add(G, "sceFontGetCharImageRect", image_rect);
    h.add(P, "scePvfGetCharGlyphImage", image<true>); h.add(G, "sceFontGetCharGlyphImage", image<false>);
    h.add(P, "scePvfGetCharGlyphImage_Clip", image_clip<true>); h.add(G, "sceFontGetCharGlyphImage_Clip", image_clip<false>);
    h.add(P, "scePvfGetKerningInfo", kerning);
    h.add(P, "scePvfPixelToPointH", convert<true, false>); h.add(P, "scePvfPixelToPointV", convert<false, false>); h.add(P, "scePvfPointToPixelH", convert<true, true>); h.add(P, "scePvfPointToPixelV", convert<false, true>);
    h.add(G, "sceFontPixelToPointH", convert<true, false>); h.add(G, "sceFontPixelToPointV", convert<false, false>); h.add(G, "sceFontPointToPixelH", convert<true, true>); h.add(G, "sceFontPointToPixelV", convert<false, true>);
}
