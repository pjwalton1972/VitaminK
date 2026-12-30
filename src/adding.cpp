// SPDX-License-Identifier: GPL-3.0-or-later
#include "adding.h"
#include "formats.h"
#include "machine.h"
#include "unpack.h"
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <memory>
#include <set>
namespace fs = std::filesystem;

bool locked_program(const Bytes& b) { // a SELF with any encrypted part
    auto r32 = [&](u64 a) { u32 v = 0; if (a <= b.size() && b.size() - a >= 4) std::memcpy(&v, &b[size_t(a)], 4); return v; }; auto r64 = [&](u64 a) { return r32(a) | u64(r32(a + 4)) << 32; };
    if (r32(0) != 0x00454353) return false;
    u64 elf = r64(0x40), info = r64(0x58); if (r32(elf) != 0x464C457F) return true;
    for (u32 i = 0, n = r32(elf + 44) & 0xFFFF; i < n && i < 64; i++) if (r64(info + i * 32 + 24) == 1 && r64(info + i * 32 + 8)) return true; // (decrypting can leave an empty part marked)
    return false;
}
// Is all of an archive there? It starts with a list of what's in it and where, so one that was cut short can be told.
std::string check_archive(const std::string& p) {
    std::error_code ec; const u64 size = std::filesystem::file_size(p, ec); std::unique_ptr<FILE, int (*)(FILE*)> f(fopen(p.c_str(), "rb"), fclose); u8 h[32];
    if (ec || !f) return "can't be read";
    if (fread(h, 1, 32, f.get()) != 32 || std::memcmp(h, "PSAR", 4)) return "isn't the kind of file it should be";
    auto n = [](const u8* b, u32 k) { u64 v = 0; while (k--) v = v << 8 | *b++; return v; };
    const u64 each = n(h + 16, 4), count = n(h + 20, 4), flags = n(h + 28, 4); if (flags & 4 || each < 30 || each > 64 || count > 1000000) return "";
    Bytes list(size_t(each * count)); if (fread(list.data(), 1, list.size(), f.get()) != list.size()) return "isn't all there: it was cut short";
    u64 last = 0; for (u64 i = 0; i < count; i++) last = std::max(last, n(&list[size_t(i * each + 25)], 5));
    return last < size ? "" : fmt("isn't all there: it's %.2f GB, and should be at least %.2f GB", double(size) / 1e9, double(last) / 1e9);
}

namespace {
std::string lower(std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c = char(c + 32); return s; }
bool ends(const std::string& s, const char* e) { size_t n = std::strlen(e); return s.size() >= n && !s.compare(s.size() - n, n, e); }
// A game's number, such as PCSB00866: four letters and five figures
bool is_id(const std::string& s) { if (s.size() != 9) return false; for (size_t i = 0; i < 9; i++) if (i < 4 ? !isalpha(u8(s[i])) : !isdigit(u8(s[i]))) return false; return true; }
std::string upper(std::string s) { for (char& c : s) c = char(toupper(u8(c))); return s; }
std::string find_id(const std::string& s) { for (size_t i = 0; i + 9 <= s.size(); i++) if (is_id(s.substr(i, 9)) && (!i || !isalnum(u8(s[i - 1]))) && (i + 9 == s.size() || !isalnum(u8(s[i + 9])))) return upper(s.substr(i, 9)); return ""; }
std::vector<std::string> split(const std::string& p) { // tidied, so nothing climbs out of where it's put
    std::vector<std::string> v; std::string c; for (size_t i = 0; i <= p.size(); i++) { if (i < p.size() && p[i] != '/' && p[i] != '\\') { c += p[i]; continue; } if (!c.empty() && c != "." && c != "..") v.push_back(c); c.clear(); } return v;
}
std::string join(const std::vector<std::string>& v, size_t from = 0) { std::string s; for (size_t i = from; i < v.size(); i++) s += (s.empty() ? "" : "/") + v[i]; return s; }
// Licences and the Vita's own bookkeeping, which we've no use for, and what computers leave about
bool junk(const std::vector<std::string>& c) {
    for (size_t i = 0; i < c.size(); i++) { std::string s = lower(c[i]); if (s == "sce_pfs" || s == "__macosx" || (s == "package" && i && lower(c[i - 1]) == "sce_sys")) return true; }
    std::string n = lower(c.back()); return n[0] == '.' || n == "thumbs.db" || n == "desktop.ini" || n == "keystone" || n == "clearsign" || ends(n, ".rif") || n == "work.bin";
}
std::string size_text(u64 n) { return n >= 1000000000 ? fmt("%.1f GB", double(n) / 1e9) : fmt("%.0f MB", std::max(1., double(n) / 1e6)); }
std::string names(const std::vector<std::string>& v) { std::string s; for (size_t i = 0; i < v.size() && i < 6; i++) s += (i ? ", " : "") + v[i]; if (v.size() > 6) s += " and " + std::to_string(v.size() - 6) + " more"; return s; }

// What a game still wants, decrypted. It's kept, so that it can be told at any time, and things can come in any order.
fs::path wanted_file(const fs::path& home, const std::string& id) { return home / "cache" / (id + ".wanted"); }
std::set<std::string> wanted(const fs::path& home, const std::string& id) {
    std::set<std::string> v; std::error_code e; if (FILE* f = fopen(wanted_file(home, id).c_str(), "rb")) { std::string s; char b[4096]; while (size_t n = fread(b, 1, sizeof b, f)) s.append(b, n); fclose(f);
        for (size_t at = 0; at < s.size();) { size_t k = std::min(s.find('\n', at), s.size()); if (k > at) v.insert(s.substr(at, k - at)); at = k + 1; } }
    std::erase_if(v, [&](const std::string& n) { size_t k = n.find('/'); return k == n.npos || fs::exists(home / n.substr(0, k) / id / n.substr(k + 1), e); }); return v;
}
void keep_wanted(const fs::path& home, const std::string& id, const std::set<std::string>& v) {
    std::error_code e; if (v.empty()) { fs::remove(wanted_file(home, id), e); return; }
    fs::create_directories(home / "cache", e); if (FILE* f = fopen(wanted_file(home, id).c_str(), "wb")) { for (auto& n : v) fprintf(f, "%s\n", n.c_str()); fclose(f); }
}

struct Stopped {};
struct Piece { fs::path file; std::vector<std::string> at; std::string kind, rel; enum { Unknown, Good, Locked } state = Unknown; bool program = false; };

// Is it what its name says? The files of a game that's still locked look like noise.
void look_at(Piece& p) {
    std::string n = lower(p.at.back()); std::unique_ptr<FILE, int (*)(FILE*)> f(fopen(p.file.c_str(), "rb"), fclose); u8 h[12]{}; if (!f || fread(h, 1, 12, f.get()) < 12) return;
    auto starts = [&](const char* s, size_t k, size_t at = 0) { return !std::memcmp(h + at, s, k); }; auto say = [&](bool good) { p.state = good ? Piece::Good : Piece::Locked; };
    if (ends(n, ".suprx") || ends(n, ".self") || ends(n, "eboot.bin")) {
        p.program = true; if (starts("\x7F" "ELF", 4)) return say(true);
        if (!starts("SCE\0", 4)) return say(false);
        std::error_code e; u64 size = fs::file_size(p.file, e); if (e || size > (128u << 20)) return;
        return say(!locked_program(read_file(p.file.string())));
    }
    if (ends(n, ".psarc")) say(starts("PSAR", 4)); else if (ends(n, ".png")) say(starts("\x89PNG", 4)); else if (ends(n, ".mp4")) say(starts("ftyp", 4, 4)); else if (ends(n, ".sfo")) say(starts("\0PSF", 4));
    else if (ends(n, ".at9") || ends(n, ".wav")) say(starts("RIFF", 4)); else if (ends(n, ".ogg")) say(starts("OggS", 4)); else if (ends(n, ".zip")) say(starts("PK", 2));
}
std::map<std::string, std::string> sfo_of(const fs::path& p) { try { return parse_sfo(read_file(p.string())); } catch (const std::exception&) { return {}; } }

// Works out which game each piece belongs to, and where in it.
struct Plan { std::string id; bool several = false, unsure = false, extras = false; };
Plan sort_out(std::vector<Piece>& all, const std::string& hint, const std::string& given) {
    Plan plan; std::set<std::string> ids; std::map<std::string, std::string> roots; // a folder with a program or a description in it -> "app" or "patch"
    std::map<std::string, std::string> root_id;
    for (Piece& p : all) { // libpgf.suprx.elf, as some tools leave them
        std::string& n = p.at.back(); std::string l = lower(n); for (const char* x : {".suprx.elf", ".suprx.self", "eboot.bin.elf", "eboot.bin.self"}) if (ends(l, x)) { n.resize(n.size() - (ends(l, ".elf") ? 4 : 5)); break; }
        l = lower(n); if (l == "patcheboot.bin" || l == "patch_eboot.bin" || l == "eboot_patch.bin") { p.kind = "patch"; p.rel = "eboot.bin"; }
        if (l == "eboot.elf" || l == "eboot.self") n = "eboot.bin";
    }
    for (Piece& p : all) if (p.rel.empty()) for (size_t i = 0; i + 1 < p.at.size(); i++) if (is_id(p.at[i])) {
        std::string before = i ? lower(p.at[i - 1]) : ""; p.kind = before == "addcont" ? "addcont" : before.find("patch") != before.npos ? "patch" : "app"; size_t from = i + 1;
        if (from + 1 < p.at.size() && upper(p.at[from]) == upper(p.at[i])) from++; // (one inside another of the same name)
        p.rel = join(p.at, from); ids.insert(upper(p.at[i])); if (p.kind == "addcont") plan.extras = true; break; }
    for (Piece& p : all) if (p.rel.empty()) {
        std::string l = lower(join(p.at)); size_t cut = 0; bool sfo = false;
        if (lower(p.at.back()) == "eboot.bin") cut = 1; else if (l == "sce_sys/param.sfo" || ends(l, "/sce_sys/param.sfo")) cut = 2, sfo = true; else if (p.at.size() > 1 && lower(p.at[p.at.size() - 2]) == "sce_module") cut = 2;
        if (!cut) continue;
        std::vector<std::string> dir(p.at.begin(), p.at.end() - long(cut)); std::string at = join(dir), &kind = roots[at]; if (kind.empty()) { kind = "app"; for (auto& d : dir) if (lower(d).find("patch") != std::string::npos || lower(d).find("update") != std::string::npos) kind = "patch"; }
        if (sfo && p.state == Piece::Good) { auto s = sfo_of(p.file); if (is_id(s["TITLE_ID"])) { ids.insert(s["TITLE_ID"]); root_id[at] = s["TITLE_ID"]; } if (s["CATEGORY"] == "gp") kind = "patch"; }
    }
    // Two programs side by side, and nothing to say which is the update: the game's own is the one with its big files.
    for (Piece& p : all) if (p.rel.empty()) {
        const std::string* best = nullptr; for (auto& [at, kind] : roots) { auto d = split(at); if (d.size() < p.at.size() && std::equal(d.begin(), d.end(), p.at.begin()) && (!best || at.size() > best->size())) best = &at; }
        if (best) { p.kind = roots[*best]; p.rel = join(p.at, split(*best).size()); }
    }
    std::vector<std::string> common; bool first = true; // loose things: without the folders that they're all in, unless the last of those is one that games have
    for (Piece& p : all) if (p.rel.empty()) { std::vector<std::string> d(p.at.begin(), p.at.end() - 1); if (first) common = d; first = false; size_t k = 0; while (k < common.size() && k < d.size() && common[k] == d[k]) k++; common.resize(k); }
    size_t strip = common.size(); if (strip) { std::string l = lower(common.back()); if (l == "movie" || l == "system" || l == "sce_module" || l == "sce_sys" || l == "data") strip--; }
    for (Piece& p : all) if (p.rel.empty()) { p.kind = "app"; p.rel = join(p.at, strip); if (ids.empty() && hint.empty()) plan.unsure = true; }
    for (Piece& p : all) if (p.rel.find('/') == p.rel.npos && ends(lower(p.rel), ".suprx")) p.rel = "sce_module/" + p.rel; // (libraries beside the program: that's not where it looks)
    plan.id = !given.empty() ? given : ids.size() == 1 ? *ids.begin() : ids.empty() ? hint : ""; plan.several = given.empty() && ids.size() > 1; return plan;
}
}

bool unwanted(const std::string& path) { auto c = split(path); return c.empty() || junk(c); }
bool still_locked(const std::string& path) { Piece p; p.file = path; p.at = split(path); look_at(p); return !p.program && p.state == Piece::Locked; }

Added add_game(const std::string& from, const std::string& data, const std::string& given, Adding& progress) {
    Added r; const fs::path home = data, staged = home / "adding", fetched = home / "fetched"; bool moved = false; std::error_code e; std::string hint, left; u64 total = 0;
    auto say = [&](const std::string& t) { r.text += (r.text.empty() ? "" : "\n\n") + t; };
    auto clear = [&] { std::error_code x; if (moved) { fs::remove_all(fetched, x); fs::rename(staged, fetched, x); if (!x) return; } fs::remove_all(staged, x); }; // (what took an hour to fetch isn't thrown away)
    try {
        if (!from.empty()) {
            const fs::path source = fs::weakly_canonical(from, e); const bool folder = fs::is_directory(source, e); hint = find_id(source.filename().string());
            // One that's here already only wants looking at
            if (folder && is_id(source.filename().string()) && fs::equivalent(source.parent_path().parent_path(), home, e)) { r.id = upper(source.filename().string()); }
            else if (e.clear(); fs::equivalent(source, fetched, e)) { clear(); e.clear(); fs::rename(source, staged, e); if (e) throw Error("what was fetched couldn't be used"); moved = true; }
            else {
                e.clear(); if (fs::equivalent(source, home, e) || fs::equivalent(source, staged, e)) throw Error("that's VitaminK's own folder. Choose the folder or archive that you made from the game");
                clear(); fs::create_directories(staged, e); std::vector<std::pair<fs::path, std::string>> files; std::unique_ptr<Archive> archive; e.clear();
                if (folder) {
                    std::string above = source.parent_path().filename().string(), prefix = is_id(source.filename().string()) ? above + "/" + source.filename().string() + "/" : ""; // (so that patch/PCSB00866 is known for what it is)
                    fs::recursive_directory_iterator i(source, fs::directory_options::skip_permission_denied, e), end; for (; !e && i != end; i.increment(e)) { std::error_code x; if (!i->is_regular_file(x) || i->is_symlink(x)) continue; if (files.size() > 100000) throw Error("that folder holds far too many files to be one game. Choose one nearer to it"); files.push_back({i->path(), prefix + fs::relative(i->path(), source, x).generic_string()}); }
                } else archive = open_archive(source.string());
                std::vector<char> want; std::vector<std::string> put; auto consider = [&](const std::string& name, u64 size) { auto c = split(name); bool ok = !c.empty() && !junk(c); want.push_back(ok); put.push_back(join(c)); if (ok) total += size; };
                if (archive) for (auto& f : archive->files()) consider(f.name, f.size); else for (auto& [p, n] : files) consider(n, fs::file_size(p, e));
                if (std::count(want.begin(), want.end(), 1) == 0) throw Error("there are no files in it");
                auto room = fs::space(home, e); if (!e && room.available < total + (64u << 20)) throw Error("it needs " + size_text(total) + " of space, and there's only " + size_text(room.available) + " free");
                progress.all = total; std::unique_ptr<FILE, int (*)(FILE*)> out(nullptr, fclose);
                auto begin = [&](size_t n) { if (progress.stop) throw Stopped{}; if (!want[n]) return false; fs::path to = staged / put[n]; std::error_code x; fs::create_directories(to.parent_path(), x); out.reset(fopen(to.c_str(), "wb")); if (!out) throw Error("a file couldn't be made: " + put[n]); return true; };
                auto give = [&](const u8* p, size_t n) { if (progress.stop) throw Stopped{}; if (fwrite(p, 1, n, out.get()) != n) throw Error("the space ran out"); progress.done += n; };
                auto end = [&] { if (fclose(out.release())) throw Error("the space ran out"); };
                if (archive) archive->unpack({begin, give, end});
                else { Bytes b(1 << 20); for (size_t n = 0; n < files.size(); n++) { if (!begin(n)) continue; std::unique_ptr<FILE, int (*)(FILE*)> in(fopen(files[n].first.c_str(), "rb"), fclose); if (!in) throw Error("a file couldn't be read: " + put[n]); while (size_t k = fread(b.data(), 1, b.size(), in.get())) give(b.data(), k); if (ferror(in.get())) throw Error("a file couldn't be read: " + put[n]); end(); } }
            }
        }
        if (r.id.empty()) {
            std::vector<Piece> all; for (fs::recursive_directory_iterator i(staged, e), end; !e && i != end; i.increment(e)) { std::error_code x; if (i->is_regular_file(x)) { Piece p; p.file = i->path(); p.at = split(fs::relative(i->path(), staged, x).generic_string()); look_at(p); all.push_back(std::move(p)); } }
            if (all.empty()) throw Error("there's nothing there to add");
            Plan plan = sort_out(all, hint, given); if (plan.several) throw Error("there's more than one game in it. Add them one at a time");
            if (plan.id.empty() || plan.unsure) { // loose files, but perhaps just the ones that a game here is waiting for
                std::set<std::string> fits; for (fs::directory_iterator i(home / "cache", e), end; !e && i != end; i.increment(e)) { if (i->path().extension() != ".wanted") continue; std::string id = i->path().stem().string(); auto want = wanted(home, id);
                    if (!want.empty() && std::all_of(all.begin(), all.end(), [&](auto& p) { return want.count(p.kind + "/" + p.rel); })) fits.insert(id); }
                e.clear(); if (fits.size() == 1) plan.id = *fits.begin();
            }
            if (plan.id.empty()) { r.which = true; r.text = "It doesn't say which game these files belong to."; return r; }
            r.id = plan.id;
            // Where a folder's data is still locked, so is all the rest of it, whether or not we can tell by looking
            std::map<std::string, std::array<size_t, 2>> data_state; for (auto& p : all) if (!p.program && p.state) data_state[p.kind][p.state == Piece::Locked]++;
            moved = false; fs::remove(home / "fetched.txt", e); e.clear(); std::vector<std::string> lost; std::set<std::string> want = wanted(home, r.id); size_t added = 0; bool data_shut = false;
            for (auto& p : all) { if (p.program || p.kind == "addcont") continue; auto s = data_state[p.kind]; const auto& a = data_state["app"]; if (p.state == Piece::Locked || (s[1] && !s[0]) || (!s[1] && !s[0] && a[1] && !a[0])) { p.state = Piece::Locked; data_shut = true; } }
            for (auto& p : all) {
                if (p.kind == "addcont") continue;
                const fs::path to = home / p.kind / r.id / p.rel; if (p.state == Piece::Locked) { if (std::error_code y; p.program && lower(p.rel) != "sce_sys/about/right.suprx" && !fs::exists(to, y)) want.insert(p.kind + "/" + p.rel); continue; }
                std::error_code x; fs::create_directories(to.parent_path(), x); x.clear(); fs::rename(p.file, to, x); if (x) lost.push_back(p.rel); else added++;
            }
            if (added) say(added == 1 ? "1 file was added." : std::to_string(added) + " files were added.");
            if (data_shut) say("Its data files are still encrypted, so they were left out. On the Vita, they have to be copied from VitaShell's \"Open decrypted\", not straight out of the game's folder.");
            keep_wanted(home, r.id, want);
            if (!lost.empty()) say("Couldn't be put in place: " + names(lost) + ".");
            if (plan.extras) say("Its extra content (addcont) was left out, as VitaminK can't use that yet.");
            clear();
        }
        // Is it all there? Loading it, without running it, tells.
        const fs::path app = home / "app" / r.id, patch = home / "patch" / r.id; r.path = app.string();
        if (!fs::is_directory(app, e)) say(fs::is_directory(patch, e) ? "This is only its update. Add the game itself too." : "So nothing could be added.");
        else {
            const std::set<std::string> want = wanted(home, r.id); keep_wanted(home, r.id, want); const bool program = want.count("app/eboot.bin") || want.count("patch/eboot.bin");
            if (!want.empty()) { std::string t; size_t n = 0; for (auto& w : want) if (n++ < 20) t += "\n\xE2\x80\xA2 " + (w.compare(0, 6, "patch/") ? w.substr(4) : "the update's " + w.substr(6)); if (n > 20) t += "\nand " + std::to_string(n - 20) + " more";
                say(std::string(want.size() == 1 ? "One more file" : "These " + std::to_string(want.size()) + " files") + " came encrypted, and will have to be decrypted on your Vita:" + t + "\n\nAdd them when you have them, all at once or a few at a time. What's here already is kept."); }
            std::string wrong; std::vector<std::string> notes;
            try { Machine m(data); m.load(app.string()); for (auto& [t, n] : m.env.problems) notes.push_back(t); } catch (const std::exception& x) { wrong = x.what(); }
            if (!fs::exists(app / "eboot.bin", e) && !fs::exists(patch / "eboot.bin", e)) wrong = "Its program, eboot.bin, isn't here yet"; else if (wrong.find("encrypted") != wrong.npos) wrong = "Its program, eboot.bin, is still encrypted. It needs decrypting on your Vita, with a tool such as FAGDec";
            else if (!wrong.empty()) wrong = "Its program can't be loaded: " + wrong;
            if (!wrong.empty() && !program) say(wrong + ".");
            for (auto& n : notes) say(n);
            size_t others = 0; for (fs::recursive_directory_iterator i(app, e), end; !e && i != end; i.increment(e)) { std::error_code x; if (i->is_regular_file(x) && !ends(lower(i->path().string()), ".suprx") && i->path().filename() != "eboot.bin") others++; }
            if (!others) say("None of its data files are here yet: only the program.");
            // Programs name their archives, so one that's missing can be told
            if (wrong.empty()) for (auto& top : {patch, app}) if (fs::exists(top / "eboot.bin", e)) { Elf elf = parse_executable(read_file((top / "eboot.bin").string())); std::set<std::string> absent;
                for (auto& g : elf.segments) for (size_t i = 0; i + 6 < g.data.size(); i++) if (!std::memcmp(&g.data[i], ".psarc", 7)) { size_t k = i; while (k && i - k < 60 && (isalnum(u8(g.data[k - 1])) || g.data[k - 1] == '_' || g.data[k - 1] == '-')) k--; std::string n(g.data.begin() + long(k), g.data.begin() + long(i + 6)); if (k < i && !fs::exists(app / n, e) && !fs::exists(patch / n, e)) absent.insert(n); }
                if (absent.size() == 1 && others) { say("It looks for " + *absent.begin() + ", which isn't here yet."); notes.push_back(""); } break; }
            r.ready = wrong.empty() && notes.empty() && others && want.empty();
        }
    } catch (const Stopped&) { clear(); r.text = "Stopped. Nothing was added."; }
    catch (const std::exception& x) { clear(); std::string w = x.what(); if (!w.empty()) w[0] = char(toupper(u8(w[0]))); r.text = w + (w.empty() || w.back() == '?' ? "" : "."); }
    return r;
}
