// SPDX-License-Identifier: GPL-3.0-or-later
// Saved games: the slots that SceAppUtil keeps them in, and the dialogs that let someone choose one. The Vita draws those
// itself; here whoever's running the machine does (see Dialog in hle.h). The slots' structures are in vita-headers. The
// dialogs' aren't, and were worked out from how a game fills them in.
#include "hle.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <ctime>
#define K e.kernel
namespace fs = std::filesystem;

namespace {
enum : u32 { BAD_PARAM = 0x80100600, SLOT_EXISTS = 0x80100640, NO_SLOT = 0x80100641, NO_PACK = 0x80010002, BUSY = 0x80020401, NULL_PARAM = 0x80020402, NOT_RUNNING = 0x80020404, NOT_FINISHED = 0x80020410, NOT_IN_USE = 0x80020411 };
constexpr u32 SLOT = 0x34C, STATUS = 0, TITLE = 4, SUBTITLE = 68, ICON = 708, USER = 772, SIZE_KB = 776, MODIFIED = 780;

// Every slot is a file with its description in it, next to the saved files themselves.
std::array<u16, 6> when(const u8* p) { std::array<u16, 6> t; std::memcpy(t.data(), p, 12); return t; } // a date, for comparing
fs::path slot_file(Env& e, u32 id) { auto w = e.vfs.resolve("savedata0:sce_sys/slots/" + fmt("%03u", id)); return w.ok ? w.host : fs::path(); }
bool read_slot(Env& e, u32 id, Bytes& d) {
    fs::path p = slot_file(e, id); std::error_code ec; if (p.empty() || !fs::exists(p, ec)) return false;
    d = read_file(p.string()); return d.size() == SLOT;
}
void write_slot(Env& e, u32 id, u32 param, u32 kb) {
    fs::path p = slot_file(e, id); if (p.empty()) return;
    std::error_code ec; fs::create_directories(p.parent_path(), ec); Bytes d(SLOT); std::memcpy(d.data(), e.mem.host(param, SLOT), SLOT);
    time_t s = time_t(e.unix_us() / 1000000); tm m{}; gmtime_r(&s, &m); u16 v[6] = {u16(m.tm_year + 1900), u16(m.tm_mon + 1), u16(m.tm_mday), u16(m.tm_hour), u16(m.tm_min), u16(m.tm_sec)};
    std::memcpy(&d[MODIFIED], v, 12); if (kb) std::memcpy(&d[SIZE_KB], &kb, 4);
    if (FILE* f = fopen(p.c_str(), "wb")) { fwrite(d.data(), 1, d.size(), f); fclose(f); }
}
std::string in_save(Env& e, u32 p) { std::string s = p ? e.mem.cstr(p) : ""; return s.find(':') == s.npos ? "savedata0:" + s : s; }

u32 save(Env& e, Ptr<u32> slot, u32 files, u32 n, u32, Ptr<u32> need) {
    if (!files || n > 64) return BAD_PARAM;
    if (need) need.write(e, 0);
    u64 total = 0;
    for (u32 i = 0; i < n; i++) {
        u32 f = files + i * 64; std::string name = in_save(e, e.mem.read<u32>(f)); u32 from = e.mem.read<u32>(f + 4), size = e.mem.read<u32>(f + 8), mode = e.mem.read<u32>(f + 24); u64 at = e.mem.read<u64>(f + 16);
        auto w = e.vfs.resolve(name); std::error_code ec; if (!w.ok || w.app || w.system || w.rel.empty()) return BAD_PARAM;
        if (mode == 2) { fs::create_directories(w.host, ec); continue; }
        fs::create_directories(w.host.parent_path(), ec); FILE* o = fopen(w.host.c_str(), at ? "r+b" : "wb"); if (!o && at) o = fopen(w.host.c_str(), "wb");
        if (!o) return 0x80010005;
        fseeko(o, off_t(at), SEEK_SET); bool ok = !size || fwrite(e.mem.host(from, size), 1, size, o) == size; ok = !fclose(o) && ok; if (!ok) return 0x80100643;
        total += size;
    }
    if (slot && slot.read(e, 1)) write_slot(e, slot.read(e), slot.read(e, 1), u32((total + 1023) / 1024));
    return 0;
}
constexpr const char* SAFE = "savedata0:sce_sys/safemem.dat";
Bytes safe(Env& e) { Bytes d; auto w = e.vfs.resolve(SAFE); std::error_code ec; if (w.ok && fs::exists(w.host, ec)) d = read_file(w.host.string()); d.resize(0x10000); return d; }
u32 remove(Env& e, Ptr<u32> slot, u32 files, u32 n, u32) {
    if (n > 64) return BAD_PARAM;
    std::error_code ec;
    for (u32 i = 0; i < n && files; i++) { auto w = e.vfs.resolve(in_save(e, e.mem.read<u32>(files + i * 44))); if (w.ok && !w.app && !w.system && !w.rel.empty()) fs::remove_all(w.host, ec); }
    if (slot) fs::remove(slot_file(e, slot.read(e)), ec);
    return 0;
}

// ---- The dialogs. One stays open while the program asks one thing after another in it: which slot, whether you're sure,
// that it's busy, and that it's done. After each answer the program either goes on to the next or finishes.
struct Save { u32 display = 1, mode = 0, result = 0, button = 0, slot = 0; std::vector<u32> slots; bool open = false, answered = false, finished = false; u64 id = 0; };
Save& state(Env& e) { if (!e.saves) e.saves = std::make_shared<Save>(); return *std::static_pointer_cast<Save>(e.saves); }

std::string text16(const Bytes& d, size_t at, size_t max) { // the slots' text is said to be UTF-16, but games put UTF-8 in it
    std::string s; for (size_t i = 0; i < max * 2 && d[at + i]; i++) s += char(d[at + i]); if (s.size() != 1) return s;
    s.clear(); for (size_t i = 0; i < max; i++) { u32 c = d[at + i * 2] | u32(d[at + i * 2 + 1]) << 8; if (!c) break; if (c < 0x80) s += char(c); else if (c < 0x800) { s += char(0xC0 | c >> 6); s += char(0x80 | (c & 63)); } else { s += char(0xE0 | c >> 12); s += char(0x80 | (c >> 6 & 63)); s += char(0x80 | (c & 63)); } }
    return s;
}
std::string describe(Env& e, u32 id, bool& there) {
    Bytes d; there = read_slot(e, id, d); if (!there) return "";
    u16 t[6]; std::memcpy(t, &d[MODIFIED], 12); std::string s = text16(d, TITLE, 32), sub = text16(d, SUBTITLE, 64);
    return (s.empty() ? fmt("Save %u", id) : s) + "\t" + (sub.empty() ? "" : sub + "\n") + fmt("%u/%02u/%u %02u:%02u", t[2], t[1], t[0], t[3], t[4]);
}
u32 ask(Env& e, u32 p) {
    Save& s = state(e); auto w = [&](u32 o) { return e.mem.read<u32>(p + o); };
    // sdk 0, common 4 (76 bytes), mode 80, what it's for 84 (1 save, 2 load, 3 delete), then what each mode needs: fixed 88, list 92, message 96, system message 100, error 104, progress 108
    s.mode = w(80); if (s.mode < 1 || s.mode > 6) return 0x80100B02; if (u32 d = w(84)) s.display = d; u32 q = w(84 + s.mode * 4);
    s.open = true; s.answered = false; s.result = 0; s.button = 0; const char* verb = s.display == 1 ? "Save" : s.display == 2 ? "Load" : "Delete"; const char* doing = s.display == 1 ? "Saving" : s.display == 2 ? "Loading" : "Deleting";
    Dialog d; d.kind = Dialog::Message; d.mode = 100 + s.mode; d.title = verb; bool there;
    auto yes_no = [&] { d.buttons = {"Yes", "No"}; d.ids = {1, 2}; }; auto ok = [&] { d.buttons = {"OK"}; d.ids = {1}; };
    if (s.mode == 1) { if (q) s.slot = e.mem.read<u32>(q); s.answered = true; return 0; } // one slot, already chosen
    if (s.mode == 2) {
        u32 list = q ? e.mem.read<u32>(q) : 0, n = q ? e.mem.read<u32>(q + 4) : 0; if (list && n) { s.slots.clear(); for (u32 i = 0; i < std::min(n, 256u); i++) s.slots.push_back(e.mem.read<u32>(list + i * 16)); }
        d.text = s.display == 1 ? "Where would you like to save?" : s.display == 2 ? "Which would you like to load?" : "Which would you like to delete?";
        bool one = false; // new saves are put in the first empty slot that's shown, so one's enough
        for (u32 id : s.slots) { std::string t = describe(e, id, there); if (there) { d.buttons.push_back(t); d.ids.push_back(0x10000 | id); } else if (s.display == 1 && !one) { one = true; d.buttons.push_back("New save"); d.ids.push_back(0x10000 | id); } }
        if (d.buttons.empty()) d.text = "There's nothing saved yet.";
        d.buttons.push_back("Cancel"); d.ids.push_back(0);
    } else if (s.mode == 4 && q) {
        u32 type = e.mem.read<u32>(q), value = e.mem.read<u32>(q + 4); s.slot = e.mem.read<u32>(q + 8); std::string name = describe(e, s.slot, there); if (auto tab = name.find('\t'); tab != name.npos) name[tab] = '\n';
        name = name.empty() ? "" : "\n\n" + name;
        switch (type) {
        case 1: d.text = "There's nothing saved there."; ok(); break;
        case 2: d.text = std::string(verb) + (s.display == 3 ? " this?" : s.display == 2 ? " this game?" : " the game?") + name; yes_no(); break;
        case 3: d.text = "Save over this one?" + name; yes_no(); break;
        case 4: case 5: d.text = std::string(doing) + "..."; break;
        case 6: d.text = s.display == 1 ? "Saved." : s.display == 2 ? "Loaded." : "Deleted."; ok(); break;
        case 7: d.text = "Stop?"; yes_no(); break;
        case 8: d.text = "That saved game is damaged." + name; ok(); break;
        case 9: case 10: d.text = fmt("There isn't enough free space. %u KB more is needed.", value); ok(); break;
        default: d.text = "Carry on?"; yes_no(); }
    } else if (s.mode == 3 && q) { d.text = e.mem.read<u32>(q + 4) ? e.mem.cstr(e.mem.read<u32>(q + 4)) : ""; u32 b = e.mem.read<u32>(q); if (b == 1) yes_no(); else if (b != 2) ok(); }
    else if (s.mode == 5 && q) { d.text = fmt("Something went wrong.\n(%08X)", e.mem.read<u32>(q)); ok(); }
    else { d.text = std::string(doing) + "..."; d.progress = 0; }
    static u64 ids = u64(1) << 32; d.id = s.id = ++ids; e.dialog = d; if (e.on_dialog) e.on_dialog(e.dialog);
    return 0;
}
void look(Env& e) { // has it been answered?
    Save& s = state(e); if (!s.open || s.answered || e.dialog.id != s.id || !e.dialog.done) return;
    Dialog d = e.dialog; e.dialog = {}; s.answered = true; u32 v = d.button && size_t(d.button) <= d.ids.size() ? d.ids[size_t(d.button - 1)] : 0;
    s.result = d.aborted ? 2 : v ? 0 : 1; s.button = v & 0x10000 ? 0 : v; if (v & 0x10000) s.slot = v & 0xFFFF;
}
u32 init(Env& e, u32 p) {
    if (!p) return NULL_PARAM;
    Save& s = state(e); if (s.open || e.dialog.kind) return BUSY;
    s = {}; u32 r = ask(e, p); if (r) s = {}; return r;
}
u32 go_on(Env& e, u32 p) { Save& s = state(e); look(e); if (!s.open || s.finished) return NOT_RUNNING; if (!p) return NULL_PARAM; return ask(e, p); }
u32 finish(Env& e, u32) { Save& s = state(e); if (!s.open) return NOT_RUNNING; s.finished = true; if (e.dialog.id == s.id) e.dialog = {}; return 0; }
u32 result(Env& e, Ptr<u32> r) {
    Save& s = state(e); look(e); if (!s.open) return NOT_IN_USE;
    if (!s.answered) return NOT_FINISHED;
    if (!r) return NULL_PARAM;
    r.write(e, s.mode); r.write(e, s.result, 1); r.write(e, s.button, 2); r.write(e, s.slot, 3);
    if (Ptr<u32> info{r.read(e, 4)}; info) { // whether there's anything in the slot, and what
        Bytes d; bool there = read_slot(e, s.slot, d); info.write(e, there); u32 at = info.read(e, 1); if (at && there) std::memcpy(e.mem.host(at, SLOT), d.data(), SLOT);
    }
    return 0;
}
}

void register_saves(Hle& h) {
    const char *U = "SceAppUtil", *C = "SceCommonDialog";
    // How much the program may keep, as its param.sfo says, and how much it has. (In KB; no limit is given as 0.)
    h.add(U, "sceAppUtilSaveDataGetQuota", +[](Env& e, Ptr<u32> room, Ptr<u32> used, u32) -> u32 {
        if (!room || !used) return BAD_PARAM;
        u32 most = 0; u64 all = 0; std::error_code ec;
        try { auto w = e.vfs.resolve("app0:sce_sys/param.sfo"); Bytes d; if (!w.host.empty()) d = read_file(w.host.string()); else if (e.vfs.package && e.vfs.package->has(w.rel)) d = e.vfs.package->read(w.rel); if (!d.empty()) { auto s = parse_sfo(d); if (s.count("SAVEDATA_MAX_SIZE")) most = u32(std::stoul(s["SAVEDATA_MAX_SIZE"])); } } catch (const std::exception&) {}
        if (auto w = e.vfs.resolve("savedata0:"); w.ok) for (auto i = fs::recursive_directory_iterator(w.host, ec), end = fs::recursive_directory_iterator(); !ec && i != end; i.increment(ec)) if (i->is_regular_file(ec)) all += (i->file_size(ec) + 1023) / 1024;
        room.write(e, most); used.write(e, most ? u32(std::min<u64>(all, most)) : u32(all)); return 0; });
    h.add(U, "sceAppUtilSaveDataDataSave", save); h.add(U, "sceAppUtilSaveDataDataRemove", remove);
    h.add(U, "sceAppUtilSaveDataSlotGetParam", +[](Env& e, u32 id, u32 p, u32) -> u32 { if (!p) return BAD_PARAM; Bytes d; if (!read_slot(e, id, d)) return NO_SLOT; std::memcpy(e.mem.host(p, SLOT), d.data(), SLOT); return 0; });
    h.add(U, "sceAppUtilSaveDataSlotSetParam", +[](Env& e, u32 id, u32 p, u32) -> u32 { if (!p) return BAD_PARAM; Bytes d; if (!read_slot(e, id, d)) return NO_SLOT; write_slot(e, id, p, 0); return 0; });
    h.add(U, "sceAppUtilSaveDataSlotCreate", +[](Env& e, u32 id, u32 p, u32) -> u32 { if (!p) return BAD_PARAM; Bytes d; if (read_slot(e, id, d)) return SLOT_EXISTS; write_slot(e, id, p, 0); return 0; });
    // Lists the slots that are in use, or those that aren't. The list goes in the space the program gives, 16 bytes for each. (Worked out from how Mind Zero asks.)
    h.add(U, "sceAppUtilSaveDataSlotSearch", +[](Env& e, Ptr<u32> room, Ptr<u32> what, Ptr<u32> found, u32) -> u32 {
        if (!room || !what || !found) return BAD_PARAM;
        const u32 type = what.read(e), from = what.read(e, 1), n = std::min(what.read(e, 2), 256u), key = what.read(e, 3); const bool down = what.read(e, 4) == 1; struct Hit { u32 id, status, user, kb; u8 when[16]; }; std::vector<Hit> hits;
        for (u32 id = from; id < from + n; id++) { Bytes d; const bool there = read_slot(e, id, d); if (there == (type == 1)) continue; Hit h{id, 0, 0, 0, {}}; if (there) { std::memcpy(&h.status, &d[STATUS], 4); std::memcpy(&h.user, &d[USER], 4); std::memcpy(&h.kb, &d[SIZE_KB], 4); std::memcpy(h.when, &d[MODIFIED], 16); } hits.push_back(h); }
        auto before = [&](const Hit& a, const Hit& b) { return key == 1 ? i32(a.user) < i32(b.user) : key == 2 ? a.kb < b.kb : key == 3 ? when(a.when) < when(b.when) : a.id < b.id; };
        std::stable_sort(hits.begin(), hits.end(), [&](const Hit& a, const Hit& b) { return down ? before(b, a) : before(a, b); });
        Ptr<u32> list{room.read(e)}; const u32 fits = list ? room.read(e, 1) / 16 : 0; for (u32 i = 0; i < hits.size() && i < fits; i++) { const u32 v[] = {hits[i].id, hits[i].status, hits[i].user, 0}; for (u32 k = 0; k < 4; k++) list.write(e, v[k], i * 4 + k); }
        found.write(e, u32(hits.size())); found.write(e, hits.empty() ? 0 : list.addr, 1); return 0; });
    h.add(U, "sceAppUtilSaveDataSlotDelete", +[](Env& e, u32 id, u32) -> u32 { std::error_code ec; return fs::remove(slot_file(e, id), ec) ? 0 : u32(NO_SLOT); });
    // Things that were bought separately: a folder for each, in addcont0:. There's no shop.
    h.add(U, "sceAppUtilDrmOpen", +[](Env& e, u32 name, u32) -> u32 { FileInfo i; return name && !e.vfs.stat("addcont0:" + e.mem.cstr(name, 16), i) && i.dir ? 0 : u32(NO_PACK); });
    h.add(U, "sceAppUtilAddcontMount", +[](Env& e, u32, u32) -> u32 { FileInfo i; return e.vfs.stat("addcont0:", i) ? u32(NO_PACK) : 0; }); h.add(U, "sceAppUtilAddcontUmount", +[](Env&, u32) { return 0u; });
    // Another game's saves, which these ask for by its name. (How isn't known, so there are never any.)
    h.add(U, "sceAppUtilSaveDataMount", +[](Env&, u32, u32) { return u32(NO_SLOT); }); h.add(U, "sceAppUtilSaveDataUmount", +[](Env&, u32) { return 0u; });
    // 64 KB that's kept apart from the saves
    h.add(U, "sceAppUtilSaveSafeMemory", +[](Env& e, u32 p, u32 n, u64 at) -> u32 { if (!p || at > 0x10000 || n > 0x10000 - at) return BAD_PARAM; Bytes d = safe(e); std::memcpy(d.data() + at, e.mem.host(p, n), n); auto w = e.vfs.resolve(SAFE); std::error_code ec; fs::create_directories(w.host.parent_path(), ec); FILE* f = w.ok ? fopen(w.host.c_str(), "wb") : nullptr; if (!f) return 0x80010005; const bool ok = fwrite(d.data(), 1, d.size(), f) == d.size(); return !fclose(f) && ok ? n : 0x80010005; });
    h.add(U, "sceAppUtilLoadSafeMemory", +[](Env& e, u32 p, u32 n, u64 at) -> u32 { if (!p || at > 0x10000 || n > 0x10000 - at) return BAD_PARAM; Bytes d = safe(e); std::memcpy(e.mem.host(p, n), d.data() + at, n); return n; });
    h.add(U, "sceAppUtilDrmClose sceAppUtilStoreBrowse", +[](Env&, u32, u32) { return 0u; });

    h.add(C, "sceSaveDataDialogInit", init); h.add(C, "sceSaveDataDialogContinue", go_on); h.add(C, "sceSaveDataDialogFinish", finish); h.add(C, "sceSaveDataDialogGetResult", result);
    h.add(C, "sceSaveDataDialogGetStatus", +[](Env& e) { Save& s = state(e); return s.finished ? 2u : s.open ? 1u : 0u; });
    h.add(C, "sceSaveDataDialogGetSubStatus", +[](Env& e) { look(e); Save& s = state(e); return !s.open ? 0u : s.answered ? 2u : 1u; });
    h.add(C, "sceSaveDataDialogSubClose", +[](Env& e) -> u32 { Save& s = state(e); if (!s.open) return NOT_RUNNING; if (e.dialog.id == s.id) e.dialog = {}; s.answered = true; return 0; }); // the program's done with a "please wait"
    h.add(C, "sceSaveDataDialogAbort", +[](Env& e) -> u32 { Save& s = state(e); if (!s.open) return NOT_RUNNING; if (e.dialog.id == s.id) e.dialog = {}; s.answered = s.finished = true; s.result = 2; return 0; });
    h.add(C, "sceSaveDataDialogTerm", +[](Env& e) -> u32 { Save& s = state(e); if (!s.open) return NOT_IN_USE; if (!s.finished) return NOT_FINISHED; s = {}; return 0; });
    h.add(C, "sceSaveDataDialogProgressBarSetValue", +[](Env& e, u32, u32 v) -> u32 { if (state(e).open && e.dialog.id == state(e).id) e.dialog.progress = int(std::min(v, 100u)); return 0; });
    h.add(C, "sceSaveDataDialogProgressBarInc", +[](Env& e, u32, u32 v) -> u32 { if (state(e).open && e.dialog.id == state(e).id) e.dialog.progress = std::min(e.dialog.progress + int(std::min(v, 100u)), 100); return 0; });
}
