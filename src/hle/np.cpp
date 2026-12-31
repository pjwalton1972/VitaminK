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
    void save() { std::error_code ec; if (file.empty()) return; std::filesystem::create_directories(file.parent_path(), ec); std::ofstream f(file); for (u32 n : got) f << n << "\n"; }
};
Trophies& trophies(Env& e) { if (!e.trophies) e.trophies = std::make_shared<Trophies>(); return *std::static_pointer_cast<Trophies>(e.trophies); }

// Dialogs that are over as soon as they're opened.
u32 quick[2]; // 0 the network check, 1 the trophies being set up: 0 closed, 2 finished

}

void register_np(Hle& h) {
    quick[0] = quick[1] = 0;
    const char *M = "SceNpManager", *T = "SceNpTrophy", *C = "SceCommonDialog", *S = "SceScreenShot", *G = "SceSystemGesture";
    h.add(M, "sceNpInit", +[](Env&, u32, u32) { return 0u; }); h.add(M, "sceNpTerm sceNpCheckCallback sceNpUnregisterServiceStateCallback", +[](Env&) { return 0u; });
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
    h.add(T, "sceNpTrophyGetTrophyUnlockState", +[](Env& e, u32, u32, Ptr<u32> flags, Ptr<u32> n) { for (u32 i = 0; i < 4; i++) { u32 v = 0; for (u32 k = 0; k < 32; k++) v |= u32(trophies(e).got.count(i * 32 + k)) << k; flags.write(e, v, i); } if (n) n.write(e, trophies(e).total ? trophies(e).total : 128); return 0u; });

    h.add(C, "sceNetCheckDialogInit", +[](Env&, u32 p) -> u32 { if (!p) return NULL_PARAM; quick[0] = 2; return 0; }); h.add(C, "sceNpTrophySetupDialogInit", +[](Env&, u32 p) -> u32 { if (!p) return NULL_PARAM; quick[1] = 2; return 0; });
    h.add(C, "sceNetCheckDialogGetStatus", +[](Env&) { return quick[0]; }); h.add(C, "sceNpTrophySetupDialogGetStatus", +[](Env&) { return quick[1]; });
    h.add(C, "sceNetCheckDialogTerm", +[](Env&) -> u32 { if (!quick[0]) return NOT_IN_USE; quick[0] = 0; return 0; }); h.add(C, "sceNpTrophySetupDialogTerm", +[](Env&) -> u32 { if (!quick[1]) return NOT_IN_USE; quick[1] = 0; return 0; });
    h.add(C, "sceNetCheckDialogAbort sceNpTrophySetupDialogAbort", +[](Env&) { return 0u; });
    h.add(C, "sceNetCheckDialogGetResult", +[](Env& e, Ptr<u32> r) -> u32 { if (!r) return NULL_PARAM; r.write(e, 1); r.write(e, 0, 1); return 0; }); // 1: cancelled
    h.add(C, "sceNpTrophySetupDialogGetResult", +[](Env& e, Ptr<u32> r) -> u32 { if (!r) return NULL_PARAM; r.write(e, 0); return 0; });

    h.add(S, "sceScreenShotEnable sceScreenShotDisable sceScreenShotCapture", +[](Env&) { return 0u; }); h.add(S, "sceScreenShotSetParam", +[](Env&, u32) { return 0u; }); h.add(S, "sceScreenShotSetOverlayImage", +[](Env&, u32, u32, u32) { return 0u; });

    h.add(G, "sceSystemGestureInitializePrimitiveTouchRecognizer sceSystemGestureFinalizePrimitiveTouchRecognizer sceSystemGestureResetPrimitiveTouchRecognizer sceSystemGestureUpdatePrimitiveTouchRecognizer sceSystemGestureCreateTouchRecognizer sceSystemGestureUpdateTouchRecognizer sceSystemGestureResetTouchRecognizer sceSystemGestureUpdateTouchRecognizerRectangle", +[](Env&, u32) { return 0u; });
    h.add(G, "sceSystemGestureGetTouchEventsCount sceSystemGestureGetPrimitiveTouchEventsCount", +[](Env&, u32) { return 0u; });
    h.add(G, "sceSystemGestureGetTouchEventByIndex sceSystemGestureGetTouchEventByEventID sceSystemGestureGetPrimitiveTouchEventByIndex sceSystemGestureGetPrimitiveTouchEventByPrimitiveID", +[](Env&, u32, u32, u32) { return 0x80890003u; }); // there isn't one
}
