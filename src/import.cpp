// SPDX-License-Identifier: GPL-3.0-or-later
#include "import.h"
#include "formats.h"
#include "pgf.h"
#include <algorithm>
#include <filesystem>
#include <set>
#include <ft2build.h>
#include FT_FREETYPE_H
namespace fs = std::filesystem;

static std::string lower(std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c = char(c + 32); return s; }
static Bytes start_of(const fs::path& p, size_t n) { Bytes b(n); FILE* f = fopen(p.c_str(), "rb"); if (!f) return {}; b.resize(fread(b.data(), 1, n, f)); fclose(f); return b; }
struct FontCheck { // really opens it: a file can start like a font and be damaged, or be nothing but pictures
    FT_Library ft = nullptr; FontCheck() { if (FT_Init_FreeType(&ft)) ft = nullptr; } ~FontCheck() { if (ft) FT_Done_FreeType(ft); }
    FontCheck(const FontCheck&) = delete; FontCheck& operator=(const FontCheck&) = delete;
    bool operator()(const fs::path& p) { FT_Face f; if (!ft || FT_New_Face(ft, p.c_str(), 0, &f)) return false; bool ok = FT_IS_SCALABLE(f) && f->num_glyphs > 0 && f->charmap; FT_Done_Face(f); return ok; }
};
static bool locked(const Bytes& b) { // a SELF with any encrypted part
    auto r32 = [&](u64 a) { u32 v = 0; if (a <= b.size() && b.size() - a >= 4) std::memcpy(&v, &b[size_t(a)], 4); return v; }; auto r64 = [&](u64 a) { return r32(a) | u64(r32(a + 4)) << 32; };
    if (r32(0) != 0x00454353) return false;
    u64 elf = r64(0x40), info = r64(0x58); if (r32(elf) != 0x464C457F) return true;
    for (u32 i = 0, n = r32(elf + 44) & 0xFFFF; i < n && i < 64; i++) if (r64(info + i * 32 + 24) == 1 && r64(info + i * 32 + 8)) return true; // (decrypting can leave an empty part marked)
    return false;
}

static std::string sony_name(const std::string& stem) { return stem == "libsceft2" ? "libSceFt2" : stem; } // (as the Vita spells it)

SystemFiles look_through(const std::string& folder) {
    SystemFiles r; FontCheck usable; std::set<std::string> have, shut; std::error_code e;
    fs::recursive_directory_iterator i(folder, fs::directory_options::skip_permission_denied, e), end; // (links to folders aren't followed)
    std::vector<fs::path> files;
    for (; !e && i != end; i.increment(e)) {
        std::error_code x; if (i.depth() >= 8 && i->is_directory(x)) { i.disable_recursion_pending(); continue; }
        if (!i->is_regular_file(x) || i->is_symlink(x)) continue;
        if (++r.looked_at > 50000) { r.too_many = true; break; }
        std::string ext = lower(i->path().extension().string());
        if (ext == ".pvf" || ext == ".pgf" || ext == ".suprx" || ext == ".elf" || ext == ".self") files.push_back(i->path());
    }
    std::sort(files.begin(), files.end());
    for (auto& p : files) {
        std::string name = p.filename().string(), n = lower(name), ext = lower(p.extension().string()), stem = lower(p.stem().string()); std::error_code x;
        if (stem.size() > 6 && stem.substr(stem.size() - 6) == ".suprx") stem.resize(stem.size() - 6); // libpgf.suprx.elf, as decrypting leaves it
        u64 size = fs::file_size(p, x);
        if (x || !size || size > 64 << 20) { r.unreadable.push_back(name); continue; }
        if (ext == ".pvf" || ext == ".pgf") {
            bool pvf = ext == ".pvf", good = pvf && usable(p); if (!pvf) try { Pgf(std::make_shared<Bytes>(start_of(p, size_t(size)))); good = true; } catch (const Error&) {}
            if (!good) { r.unreadable.push_back(name); continue; }
            if (!have.insert(n).second) continue;
            (pvf ? r.fonts : r.old_fonts).push_back({p.string(), std::string("sa0/data/font/") + (pvf ? "pvf/" : "pgf/") + n});
            if (pvf) { auto is = [&](const char* s) { return n.rfind(s, 0) == 0; }; r.latin |= is("ltn"); r.japanese |= is("jpn"); r.korean |= is("kr"); r.chinese |= is("cn"); }
        } else if (stem == "libpvf" || stem == "libpgf" || stem == "libsceft2") {
            if (have.count(stem)) continue;
            Bytes b = start_of(p, size_t(size)); if (locked(b)) { shut.insert(stem); continue; }
            try { parse_executable(b); } catch (const std::exception&) { r.unreadable.push_back(name); continue; }
            have.insert(stem); r.modules.push_back({p.string(), "vs0/sys/external/" + sony_name(stem) + ".suprx"});
        }
    }
    for (auto& s : shut) if (!have.count(s)) r.encrypted.push_back(sony_name(s) + ".suprx"); // (not if there's a decrypted one beside it)
    return r;
}

static std::string count(size_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); }
static std::string names(const std::vector<std::string>& v) { std::string s; for (size_t i = 0; i < v.size() && i < 6; i++) s += (i ? ", " : "") + v[i]; if (v.size() > 6) s += " and " + std::to_string(v.size() - 6) + " more"; return s; }
static std::string languages(const SystemFiles& i, bool there) { std::vector<std::string> v; if (i.latin == there) v.push_back("Latin"); if (i.japanese == there) v.push_back("Japanese"); if (i.korean == there) v.push_back("Korean"); if (i.chinese == there) v.push_back("Chinese"); return names(v); }
static bool keep(const SystemFiles::Item& it, const fs::path& data) {
    fs::path to = data / it.to, part = to; part += ".part"; std::error_code e;
    fs::create_directories(to.parent_path(), e); e.clear();
    if (fs::equivalent(it.from, to, e)) return true; // it's already the one in use
    e.clear(); fs::copy_file(it.from, part, fs::copy_options::overwrite_existing, e);
    std::error_code a, b; if (!e && fs::file_size(part, a) == fs::file_size(it.from, b) && !a && !b) { fs::rename(part, to, e); if (!e) return true; }
    fs::remove(part, a); return false;
}
static std::string sony_note(const std::string& data) {
    std::error_code e; auto has = [&](const char* n) { return fs::exists(fs::path(data) / "vs0/sys/external" / (std::string(n) + ".suprx"), e); };
    bool pgf = has("libpgf"), pvf = has("libpvf"), ft2 = has("libSceFt2"); std::string s;
    if (pgf || (pvf && ft2)) s = std::string("Programs use ") + (!pvf || !ft2 ? "libpgf" : pgf ? "libpgf and libpvf" : "libpvf") + " in place of VitaminK's.";
    if (pvf && !ft2) s += std::string(s.empty() ? "" : " ") + "libpvf can't be used without libSceFt2, so VitaminK's does its job.";
    return s;
}
std::string import_folder(const std::string& folder, const std::string& data) {
    SystemFiles i = look_through(folder); std::string s; auto say = [&](const std::string& t) { s += (s.empty() ? "" : "\n\n") + t; }; std::vector<std::string> lost; size_t kept[3]{};
    const std::vector<SystemFiles::Item>* sets[3] = {&i.fonts, &i.old_fonts, &i.modules};
    for (int k = 0; k < 3; k++) for (auto& it : *sets[k]) if (keep(it, data)) kept[k]++; else lost.push_back(fs::path(it.from).filename().string());
    if (kept[0]) say("Fonts: " + count(kept[0], "is", "are") + " in and ready to use (" + languages(i, true) + ").");
    if (kept[1]) say("Older fonts (.pgf): " + count(kept[1], "is", "are") + " in and ready to use.");
    if (kept[2]) say("Sony's own libraries: " + count(kept[2], "is", "are") + " in. " + sony_note(data));
    if (!i.encrypted.empty()) say("Still encrypted: " + names(i.encrypted) + ". Those need decrypting on your Vita first. Text works without them.");
    if (!i.unreadable.empty()) say("Not what they should be, so left alone: " + names(i.unreadable) + ".");
    if (!lost.empty()) say("Couldn't be copied: " + names(lost) + ". Is there enough space?");
    std::error_code gone; bool before = !kept[0] && fs::exists(fs::path(data) / "sa0/data/font/pvf", gone); // (from another time)
    if (!kept[0] && lost.empty() && !before) say("Missing: the fonts. They're the .pvf files in sa0:data/font/pvf on the Vita.");
    else if (kept[0] && !(i.latin && i.japanese && i.korean && i.chinese)) say("Missing: fonts for " + languages(i, false) + ".");
    if (i.too_many) say("That folder holds a great many files, so not all of them were looked at. Try one nearer the fonts.");
    if (s.empty()) say("There's nothing in that folder that VitaminK can use.");
    return s;
}
std::string imported(const std::string& data) {
    SystemFiles i = look_through(data + "/sa0/data/font"), m = look_through(data + "/vs0/sys/external"); std::string s;
    if (i.fonts.empty()) s = "No fonts from a Vita yet, so programs' text uses this device's own.";
    else s = count(i.fonts.size(), "font", "fonts") + " from your Vita (" + languages(i, true) + ").";
    if (!i.old_fonts.empty()) s += "\n" + count(i.old_fonts.size(), "older font", "older fonts") + ".";
    if (!m.modules.empty()) s += "\n" + count(m.modules.size(), "of Sony's own libraries", "of Sony's own libraries") + ". " + sony_note(data);
    return s;
}
