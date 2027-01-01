// SPDX-License-Identifier: GPL-3.0-or-later
// PlayStation Network, which nobody's signed in to, and trophies, which are kept here. Also screenshots and touch
// gestures, so far only as much as a program needs to get past them.
#include "hle.h"
#include <cstring>
#include <fstream>
#include <set>
#define K e.kernel

namespace {
constexpr u32 SIGNED_OUT = 0x8055050B;
enum : u32 { NOT_IN_USE = 0x80020411, NOT_FINISHED = 0x80020410, NULL_PARAM = 0x80020402 };

struct Trophies {
    std::string id; u32 total = 0; std::set<u32> got; std::filesystem::path file; u32 context = 0; std::set<u32> handles;
    void open(Env& e, const std::string& name) {
        id = name; got.clear(); total = 0; count(e); if (e.vfs.data.empty()) return;
        file = e.vfs.data / "trophies" / (id + ".txt"); std::ifstream f(file); u32 n; while (f >> n) got.insert(n);
    }
    // How many there are: each has a picture in the program's own list of them. Their names and kinds can't be read.
    void count(Env& e) {
        std::shared_ptr<Vfs::File> f; const std::string at = "app0:sce_sys/trophy/" + id + "/TROPHY.TRP"; if (e.vfs.open(at, 1, f) || !f) return;
        std::string d(0x4000, 0); if (f->f) d.resize(fread(d.data(), 1, d.size(), f->f)); else d.assign(reinterpret_cast<const char*>(f->bytes.data()), std::min(d.size(), f->bytes.size()));
        for (u32 n = 0; n < 128; n++) if (d.find(fmt("TROP%03u.PNG", n)) != d.npos) total = n + 1;
    }
    // The list of them: 64 bytes, then for each file a name of 32, and where it is and how long, with the high bytes first.
    Bytes picture(Env& e, const std::string& name) {
        std::shared_ptr<Vfs::File> f; const std::string at = "app0:sce_sys/trophy/" + id + "/TROPHY.TRP"; if (e.vfs.open(at, 1, f) || !f) return {};
        auto get = [&](u64 from, size_t n) { Bytes d(n); if (f->f) { fseeko(f->f, off_t(from), SEEK_SET); if (fread(d.data(), 1, n, f->f) != n) d.clear(); } else if (from + n <= f->bytes.size()) std::copy_n(f->bytes.begin() + long(from), n, d.begin()); else d.clear(); return d; };
        auto big = [](const Bytes& d, size_t i, int n) { u64 v = 0; while (n--) v = v << 8 | d[i++]; return v; };
        const Bytes h = get(0, 64); if (h.empty() || big(h, 0, 4) != 0xDCA24D00) return {};
        for (u64 i = 0, n = std::min<u64>(big(h, 16, 4), 512); i < n; i++) { const Bytes x = get(64 + i * 64, 64); if (x.empty()) break; if (name == reinterpret_cast<const char*>(x.data())) { const u64 size = big(x, 40, 8); return size > 4 << 20 ? Bytes{} : get(big(x, 32, 8), size_t(size)); } }
        return {};
    }
    void save() { std::error_code ec; if (file.empty()) return; std::filesystem::create_directories(file.parent_path(), ec); std::ofstream f(file); for (u32 n : got) f << n << "\n"; }
};
Trophies& trophies(Env& e) { if (!e.trophies) e.trophies = std::make_shared<Trophies>(); return *std::static_pointer_cast<Trophies>(e.trophies); }

u32 give_picture(Env& e, u32 c, const std::string& name, u32 out, Ptr<u32> size) { // (without somewhere to put it, only its size is wanted)
    Trophies& t = trophies(e); if (!t.context || c != t.context) return 0x80551607;
    if (!size) return 0x80551604;
    const Bytes d = t.picture(e, name); if (d.empty()) return 0x80551617;
    if (out) { if (size.read(e) < d.size()) return 0x80551603; std::memcpy(e.mem.host(out, u32(d.size())), d.data(), d.size()); }
    size.write(e, u32(d.size())); return 0;
}
void put_text(Env& e, u32 at, const std::string& s, size_t room) { std::memset(e.mem.host(at, u32(room)), 0, room); std::memcpy(e.mem.host(at, u32(room)), s.c_str(), std::min(s.size(), room - 1)); }

// Dialogs that are over as soon as they're opened.
struct Round { u32 thread = 0; u64 last = 0; u32 quick = 0; } checks; // see sceNpCheckCallback
u32 quick[8]; // 0 the network check, 1 the trophies being set up, 2 a profile, 3 the store's till, 4 a message, 5 Facebook, 6 one whose name isn't known: 0 closed, 2 finished
// Those for which someone would have to be signed in: as if whoever's playing had looked and then closed them.
template <int N> void closed_at_once(Hle& h, const char* init, const char* status, const char* result, const char* term, const char* stop) {
    const char* C = "SceCommonDialog"; if (!*(init + 8)) C = "e537816c";
    h.add(C, init, +[](Env&, u32 p) -> u32 { if (!p) return NULL_PARAM; if (quick[N]) return 0x80020401; quick[N] = 2; return 0; }); h.add(C, status, +[](Env&) { return quick[N]; });
    if (*result) h.add(C, result, +[](Env& e, Ptr<u32> r) -> u32 { if (!quick[N]) return NOT_IN_USE; if (!r) return NULL_PARAM; r.write(e, 1); return 0; });
    h.add(C, term, +[](Env&) -> u32 { if (!quick[N]) return NOT_IN_USE; quick[N] = 0; return 0; }); if (*stop) h.add(C, stop, +[](Env&) { return u32(quick[N] ? 0x80020404 : NOT_IN_USE); });
}

}

void register_np(Hle& h) {
    for (u32& q : quick) q = 0;
    checks = {};
    const char *M = "SceNpManager", *T = "SceNpTrophy", *C = "SceCommonDialog", *S = "SceScreenShot", *G = "SceSystemGesture";
    h.add(M, "sceNpInit", +[](Env&, u32, u32) { return 0u; }); h.add(M, "sceNpTerm sceNpUnregisterServiceStateCallback", +[](Env&) { return 0u; });
    // Meant to be called once a frame. Doki-Doki Universe goes round its main loop tens of thousands of times a second until the next frame's due, calling
    // this as it goes, which would keep one of a phone's cores busy for nothing. So a thread that's back at once, several times running, rests a moment.
    h.add(M, "sceNpCheckCallback", +[](Env& e) { Round& r = checks; const u64 now = K.now(); if (r.thread != K.current->uid || now - r.last > 150) r = {K.current->uid, now, 0}; else if (r.last = now, ++r.quick > 16) { r.last = now + 250; K.sleep_until(r.last); } return 0u; });
    h.add(M, "sceNpRegisterServiceStateCallback", +[](Env&, u32, u32) { return 0u; });
    h.add(M, "sceNpGetServiceState", +[](Env& e, Ptr<u32> p) { p.write(e, 1); return 0u; }); // 1 is signed out, 2 signed in, 3 connected as well
    h.add(M, "sceNpManagerGetNpId sceNpManagerGetAccountRegion sceNpManagerGetContentRatingFlag", +[](Env&, u32, u32) { return SIGNED_OUT; });
    h.add("SceNpCommerce2", "sceNpCommerce2Init sceNpCommerce2Term", +[](Env&) { return 0u; });
    h.add("SceNpTus", "sceNpTusInit sceNpTusTerm sceNpTusDeleteTitleCtx sceNpTusDeleteRequest", +[](Env&, u32) { return 0u; });
    h.add("SceNpTus", "sceNpTusCreateTitleCtx sceNpTusCreateRequest sceNpTusSetDataAsync sceNpTusGetDataAsync sceNpTusDeleteMultiSlotDataAsync sceNpTusPollAsync sceNpTusChangeModeForOtherSaveDataOwners", +[](Env&, u32) { return SIGNED_OUT; });

    h.add(T, "sceNpTrophyInit", +[](Env&, u32) { return 0u; }); h.add(T, "sceNpTrophyTerm", +[](Env&) { return 0u; });
    h.add(T, "sceNpTrophyCreateContext", +[](Env& e, Ptr<u32> out, u32 id, u32, u32) -> u32 { if (!out || !id) return 0x80551604; Trophies& t = trophies(e); t.open(e, e.mem.cstr(id, 9) + fmt("_%02u", e.mem.read<u8>(id + 10))); t.context = K.new_uid(); out.write(e, t.context); return 0; });
    h.add(T, "sceNpTrophyDestroyContext", +[](Env& e, u32) { trophies(e).context = 0; return 0u; });
    h.add(T, "sceNpTrophyCreateHandle", +[](Env& e, Ptr<u32> out) { u32 h = K.new_uid(); trophies(e).handles.insert(h); out.write(e, h); return 0u; });
    h.add(T, "sceNpTrophyDestroyHandle sceNpTrophyAbortHandle", +[](Env& e, u32 h) { trophies(e).handles.erase(h); return 0u; });
    h.add(T, "sceNpTrophyUnlockTrophy", +[](Env& e, u32 c, u32, u32 id, Ptr<u32> platinum) -> u32 {
        Trophies& t = trophies(e); if (!t.context || c != t.context) return 0x80551607;
        if (platinum) platinum.write(e, ~0u);
        if (id > 127) return 0x8055160E;
        if (!t.got.insert(id).second) return 0x8055160F; // (which numbers mean what here is a guess)
        t.save(); logf(Log::Info, "trophy %u of %s", id, t.id.c_str()); return 0; });
    h.add(T, "sceNpTrophyGetGameInfo", +[](Env& e, u32 c, u32, Ptr<u32> about, Ptr<u32> so_far) -> u32 {
        Trophies& t = trophies(e); if (!t.context || c != t.context) return 0x80551607;
        const u32 all = std::max(t.total, u32(t.got.size())), got = u32(t.got.size());
        if (about) { std::memset(e.mem.host(about.addr + 4, 1176), 0, 1176); about.write(e, all, 2); about.write(e, all, 6); std::memcpy(e.mem.host(about.addr + 28, 128), t.id.c_str(), std::min<size_t>(t.id.size(), 127)); }
        if (so_far) { const u32 v[6] = {got, 0, 0, 0, got, all ? got * 100 / all : 0}; for (u32 i = 0; i < 6; i++) so_far.write(e, v[i], i + 1); }
        return 0; });
    // Their names and kinds are encrypted, so they're numbered here, and all bronze.
    h.add(T, "sceNpTrophyGetTrophyInfo", +[](Env& e, u32 c, u32, u32 id, Ptr<u32> about, Ptr<u32> so_far) -> u32 {
        Trophies& t = trophies(e); if (!t.context || c != t.context) return 0x80551607;
        if (id > 127 || (t.total && id >= t.total)) return 0x8055160E;
        if (about) { about.write(e, id, 1); about.write(e, 4, 2); about.write(e, ~0u, 3); about.write(e, 0, 4); put_text(e, about.addr + 20, fmt("Trophy %u", id + 1), 128); put_text(e, about.addr + 148, "", 1024); }
        if (so_far) { so_far.write(e, id, 1); so_far.write(e, t.got.count(id) != 0, 2); so_far.write(e, 0, 4); so_far.write(e, 0, 5); }
        return 0; });
    h.add(T, "sceNpTrophyGetGroupInfo", +[](Env& e, u32 c, u32, u32, Ptr<u32>, Ptr<u32>) -> u32 { Trophies& t = trophies(e); return !t.context || c != t.context ? 0x80551607 : 0x8055160D; }); // it hasn't any
    h.add(T, "sceNpTrophyGetGameIcon", +[](Env& e, u32 c, u32, u32 out, Ptr<u32> size) { return give_picture(e, c, "ICON0.PNG", out, size); });
    h.add(T, "sceNpTrophyGetGroupIcon", +[](Env& e, u32 c, u32, u32 id, u32 out, Ptr<u32> size) { return give_picture(e, c, fmt("GR%03u.PNG", id), out, size); });
    h.add(T, "sceNpTrophyGetTrophyIcon", +[](Env& e, u32 c, u32, u32 id, u32 out, Ptr<u32> size) { return give_picture(e, c, fmt("TROP%03u.PNG", id), out, size); });
    h.add(T, "sceNpTrophyGetTrophyUnlockState", +[](Env& e, u32, u32, Ptr<u32> flags, Ptr<u32> n) { for (u32 i = 0; i < 4; i++) { u32 v = 0; for (u32 k = 0; k < 32; k++) v |= u32(trophies(e).got.count(i * 32 + k)) << k; flags.write(e, v, i); } if (n) n.write(e, trophies(e).total ? trophies(e).total : 128); return 0u; });

    closed_at_once<2>(h, "sceNpProfileDialogInit", "sceNpProfileDialogGetStatus", "sceNpProfileDialogGetResult", "sceNpProfileDialogTerm", "sceNpProfileDialogAbort");
    closed_at_once<3>(h, "sceStoreCheckoutDialogInit", "sceStoreCheckoutDialogGetStatus", "sceStoreCheckoutDialogGetResult", "sceStoreCheckoutDialogTerm", "sceStoreCheckoutDialogAbort");
    closed_at_once<4>(h, "sceNpMessageDialogInit", "sceNpMessageDialogGetStatus", "sceNpMessageDialogGetResult", "sceNpMessageDialogTerm", "sceNpMessageDialogAbort");
    closed_at_once<5>(h, "sceNpSnsFacebookDialogInit", "sceNpSnsFacebookDialogGetStatus", "sceNpSnsFacebookDialogGetResult sceNpSnsFacebookDialogGetResultLongToken", "sceNpSnsFacebookDialogTerm", "sceNpSnsFacebookDialogAbort");
    closed_at_once<6>(h, "33626e2c", "b7d4c911", "d1858a78", "bebaef25", ""); // (by how Doki-Doki Universe uses them)
    h.add(C, "sceNetCheckDialogInit", +[](Env&, u32 p) -> u32 { if (!p) return NULL_PARAM; quick[0] = 2; return 0; }); h.add(C, "sceNpTrophySetupDialogInit", +[](Env&, u32 p) -> u32 { if (!p) return NULL_PARAM; quick[1] = 2; return 0; });
    h.add(C, "sceNetCheckDialogGetStatus", +[](Env&) { return quick[0]; }); h.add(C, "sceNpTrophySetupDialogGetStatus", +[](Env&) { return quick[1]; });
    h.add(C, "sceNetCheckDialogTerm", +[](Env&) -> u32 { if (!quick[0]) return NOT_IN_USE; quick[0] = 0; return 0; }); h.add(C, "sceNpTrophySetupDialogTerm", +[](Env&) -> u32 { if (!quick[1]) return NOT_IN_USE; quick[1] = 0; return 0; });
    h.add(C, "sceNetCheckDialogAbort sceNpTrophySetupDialogAbort", +[](Env&) { return 0u; });
    h.add(C, "sceNetCheckDialogGetResult", +[](Env& e, Ptr<u32> r) -> u32 { if (!r) return NULL_PARAM; r.write(e, 1); r.write(e, 0, 1); return 0; }); // 1: cancelled
    h.add(C, "sceNpTrophySetupDialogGetResult", +[](Env& e, Ptr<u32> r) -> u32 { if (!r) return NULL_PARAM; r.write(e, 0); return 0; });

    h.add(S, "sceScreenShotEnable sceScreenShotDisable sceScreenShotCapture", +[](Env&) { return 0u; }); h.add(S, "sceScreenShotGetParam", +[](Env& e, u32 p) { if (p) std::memset(e.mem.host(p, 16), 0, 16); return 0u; }); h.add(S, "sceScreenShotSetParam", +[](Env&, u32) { return 0u; }); h.add(S, "sceScreenShotSetOverlayImage", +[](Env&, u32, u32, u32) { return 0u; });

    h.add(G, "sceSystemGestureInitializePrimitiveTouchRecognizer sceSystemGestureFinalizePrimitiveTouchRecognizer sceSystemGestureResetPrimitiveTouchRecognizer sceSystemGestureUpdatePrimitiveTouchRecognizer sceSystemGestureCreateTouchRecognizer sceSystemGestureUpdateTouchRecognizer sceSystemGestureResetTouchRecognizer sceSystemGestureUpdateTouchRecognizerRectangle", +[](Env&, u32) { return 0u; });
    h.add(G, "sceSystemGestureGetTouchEventsCount sceSystemGestureGetPrimitiveTouchEventsCount", +[](Env&, u32) { return 0u; });
    h.add(G, "sceSystemGestureGetTouchEventByIndex sceSystemGestureGetTouchEventByEventID sceSystemGestureGetPrimitiveTouchEventByIndex sceSystemGestureGetPrimitiveTouchEventByPrimitiveID", +[](Env&, u32, u32, u32) { return 0x80890003u; }); // there isn't one
}
