// SPDX-License-Identifier: GPL-3.0-or-later
// PlayStation Network, which nobody's signed in to, and trophies, which are kept here. Also screenshots, touch gestures
// and films, so far only as much as a program needs to get past them.
#include "hle.h"
#include <cstring>
#include <deque>
#include <fstream>
#include <set>
#define K e.kernel

namespace {
constexpr u32 SIGNED_OUT = 0x8055050B, SVC_FILM = Hle::INTERNAL + 3; // (games know this one, and explain it)
enum : u32 { NOT_IN_USE = 0x80020411, NOT_FINISHED = 0x80020410, NULL_PARAM = 0x80020402 };

struct Trophies {
    std::string id; std::set<u32> got; std::filesystem::path file; u32 context = 0; std::set<u32> handles;
    void open(Env& e, const std::string& name) {
        id = name; got.clear(); if (e.vfs.data.empty()) return;
        file = e.vfs.data / "trophies" / (id + ".txt"); std::ifstream f(file); u32 n; while (f >> n) got.insert(n);
    }
    void save() { std::error_code ec; if (file.empty()) return; std::filesystem::create_directories(file.parent_path(), ec); std::ofstream f(file); for (u32 n : got) f << n << "\n"; }
};
Trophies& trophies(Env& e) { if (!e.trophies) e.trophies = std::make_shared<Trophies>(); return *std::static_pointer_cast<Trophies>(e.trophies); }

// Dialogs that are over as soon as they're opened.
u32 quick[2]; // 0 the network check, 1 the trophies being set up: 0 closed, 2 finished

// Films aren't played yet, so every one's over at once. The player still tells the program about each stage from a thread of its own, since that's what moves the program on.
struct Film { u32 object = 0, callback = 0, thread = 0, wait = 0; bool active = false; std::deque<u32> events; };
std::map<u32, Film>& films(Env& e) { if (!e.films) e.films = std::make_shared<std::map<u32, Film>>(); return *std::static_pointer_cast<std::map<u32, Film>>(e.films); }
constexpr u32 BAD_FILM = 0x806A0001; enum : u32 { Stopped = 1, Ready = 2, Playing = 3, Paused = 4 };
void tell(Env& e, Film& f, u32 what) { if (f.callback) { f.events.push_back(what); K.wake(f.wait); } }
u32 film_open(Env& e, u32 p) {
    if (!p) return 0;
    u32 id = K.new_uid(); Film& f = films(e)[id]; f.object = e.mem.read<u32>(p + 40); f.callback = e.mem.read<u32>(p + 44); f.wait = K.new_uid();
    if (f.callback) { //  loop: svc next (r0-r4: whose, what, which source, nothing, who to call);  blx r4;  b loop
        u32 code = e.mem.allocate(0x1000, "film"); if (!code) return 0;
        const u32 c[] = {0xEF000000 | SVC_FILM, 0xE12FFF34, 0xEAFFFFFC}; std::memcpy(e.mem.host(code, sizeof c), c, sizeof c); e.cpu.invalidate(code, sizeof c);
        u32 error = 0; Thread* t = K.create_thread("SceAvPlayer", code, 160, 0x10000, 0, 0, error); if (!t) return 0;
        f.thread = t->uid; K.start_thread(*t, 0, 0);
    }
    return id;
}
void film_next(Env& e) {
    Film* f = nullptr; for (auto& [id, x] : films(e)) if (x.thread == K.current->uid) f = &x;
    if (!f) { K.exit_current(0, true); return; }
    auto& r = e.cpu.regs(); r[4] = f->callback; r[0] = f->object; r[2] = r[3] = 0;
    if (!f->events.empty()) { r[1] = f->events.front(); f->events.pop_front(); return; }
    r[1] = 0; Thread* t = K.current; K.wait(f->wait, [f, t](u32& result) { if (f->events.empty()) return false; t->ctx.r[1] = f->events.front(); f->events.pop_front(); result = f->object; return true; });
}
}

void register_np(Hle& h) {
    quick[0] = quick[1] = 0;
    const char *M = "SceNpManager", *T = "SceNpTrophy", *C = "SceCommonDialog", *S = "SceScreenShot", *G = "SceSystemGesture", *A = "SceAvPlayer";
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
    h.add(T, "sceNpTrophyGetTrophyUnlockState", +[](Env& e, u32, u32, Ptr<u32> flags, Ptr<u32> n) { for (u32 i = 0; i < 4; i++) { u32 v = 0; for (u32 k = 0; k < 32; k++) v |= u32(trophies(e).got.count(i * 32 + k)) << k; flags.write(e, v, i); } if (n) n.write(e, 128); return 0u; });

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

    h.add_internal(SVC_FILM, film_next); h.add(A, "sceAvPlayerInit", film_open);
    h.add(A, "sceAvPlayerAddSource", +[](Env& e, u32 id, Str name) -> u32 { auto it = films(e).find(id); if (it == films(e).end()) return BAD_FILM; e.problem("films aren't played yet: " + name.get(e)); it->second.active = true; tell(e, it->second, Ready); return 0; });
    h.add(A, "sceAvPlayerStart", +[](Env& e, u32 id) -> u32 { auto it = films(e).find(id); if (it == films(e).end()) return BAD_FILM; tell(e, it->second, Playing); tell(e, it->second, Stopped); it->second.active = false; return 0; });
    h.add(A, "sceAvPlayerStop", +[](Env& e, u32 id) -> u32 { auto it = films(e).find(id); if (it == films(e).end()) return BAD_FILM; if (it->second.active) tell(e, it->second, Stopped); it->second.active = false; return 0; });
    h.add(A, "sceAvPlayerClose", +[](Env& e, u32 id) -> u32 { auto it = films(e).find(id); if (it == films(e).end()) return BAD_FILM; u32 t = it->second.thread; films(e).erase(it); if (Thread* x = K.thread(t)) { x->state = TState::Dormant; K.delete_thread(t); } return 0; });
    h.add(A, "sceAvPlayerPause sceAvPlayerResume", +[](Env& e, u32 id) -> u32 { return films(e).count(id) ? 0u : BAD_FILM; });
    h.add(A, "sceAvPlayerSetLooping sceAvPlayerSetTrickSpeed sceAvPlayerEnableStream sceAvPlayerDisableStream sceAvPlayerJumpToTime", +[](Env& e, u32 id, u32) -> u32 { return films(e).count(id) ? 0u : BAD_FILM; });
    h.add(A, "sceAvPlayerIsActive", +[](Env& e, u32 id) -> u32 { auto it = films(e).find(id); return it != films(e).end() && it->second.active; });
    h.add(A, "sceAvPlayerStreamCount sceAvPlayerGetAudioData sceAvPlayerGetVideoData", +[](Env&, u32, u32) { return 0u; });
    h.add(A, "sceAvPlayerGetStreamInfo", +[](Env&, u32, u32, u32) { return BAD_FILM; }); h.add(A, "sceAvPlayerCurrentTime", +[](Env&, u32) { return u64(0); });
}
