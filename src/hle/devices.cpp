// SPDX-License-Identifier: GPL-3.0-or-later
// Screen, buttons and touch.
#include "hle.h"
#include <algorithm>
#define K e.kernel

static constexpr double FPS = 59.940056;
static u64 vcount(Env& e) { return u64(double(K.now()) * FPS / 1e6); }
static u32 wait_vblanks(Env& e, u32 n) {
    K.sleep_until(u64(double(vcount(e) + n) * 1e6 / FPS) + 1); return 0;
}
// Counted from when the program last gave it a picture, so there may be nothing left to wait for.
static u32 wait_since_shown(Env& e, u32 n) { const u64 now = vcount(e), to = e.shown_at + n; if (to <= now) return 0; return wait_vblanks(e, u32(to - now)); }
static u32 set_fb(Env& e, Ptr<u32> p, u32) {
    if (!p) { e.fb = {}; if (e.on_show) e.on_show(0, 0, 0, 0); return 0; }
    if (p.read(e) != 0x18 && p.read(e) != 0x1C) return 0x80290001;
    FrameBuffer f{p.read(e, 1), p.read(e, 2), p.read(e, 3), p.read(e, 4), p.read(e, 5)};
    if (f.base) {
        if (!f.width || !f.height || f.width > 1920 || f.height > 1088) return 0x80290005;
        if (f.pitch < f.width || (f.pitch & 63)) return 0x80290004;
        if (f.format != 0 && f.format != 0x60800000) return 0x80290003;
        if ((f.base & 0xFF) || !e.mem.valid(f.base, f.pitch * f.height * 4)) return 0x80290002;
    }
    e.fb = f; e.flips++; e.shown_at = vcount(e); if (e.on_show) e.on_show(f.format ? 0 : f.base, f.width, f.height, f.pitch); return 0;
}
static u32 get_fb(Env& e, Ptr<u32> p, u32) {
    if (p.read(e) != 0x18 && p.read(e) != 0x1C) return 0x80290001;
    u32 v[5] = {e.fb.base, e.fb.pitch, e.fb.format, e.fb.width, e.fb.height};
    for (u32 i = 0; i < 5; i++) p.write(e, v[i], i + 1);
    return 0;
}
// Has a callback called at each refresh of the screen, until it's not wanted or it says that it's had enough. A Vita has the thread that made
// it do that, when that thread's waiting; here one of its own does, so that none are missed. (Atelier Totori counts them, to know how long to wait.)
static void each_refresh(Env& e, u32 id, u32 thread, u64 last) {
    Thread* t = K.thread(thread); if (!t) return;
    t->state = TState::Waiting; t->wait_uid = 0; t->poll = {}; t->timeout_ptr = 0; t->deadline = u64(double(last + 1) * 1e6 / FPS) + 1;
    t->on_timeout = [&e, id, thread] {
        Thread* t = K.thread(thread); auto c = K.callbacks.find(id); if (c == K.callbacks.end() || c->second.each != thread) { t->state = TState::Dormant; t->delete_on_exit = true; return; }
        K.start_thread(*t, 0, 0); t->ctx.r[0] = id; t->ctx.r[1] = 1; t->ctx.r[2] = 0; t->ctx.r[3] = c->second.common;
        t->then = [&e, id, thread] { Thread* t = K.thread(thread); if (t->exit_status) { if (auto c = K.callbacks.find(id); c != K.callbacks.end()) c->second.each = 0; t->delete_on_exit = true; return; } each_refresh(e, id, thread, vcount(e)); };
    };
}
static u32 pad(Env& e, u32 p, u32 n, bool negative) {
    if (!n || n > 64) return 0x80340001;
    for (u32 i = 0; i < n; i++, p += 0x20) {
        std::memset(e.mem.host(p, 0x20), 0, 0x20);
        e.mem.write<u64>(p, K.now()); e.mem.write<u32>(p + 8, negative ? ~e.input.buttons : e.input.buttons);
        const u8 s[4] = {e.input.lx, e.input.ly, e.input.rx, e.input.ry}; std::memcpy(e.mem.host(p + 12, 4), s, 4);
    }
    return n;
}
static u32 read_pad(Env& e, u32 p, u32 n, bool negative) {
    if (!n || n > 64) return 0x80340001;
    const u64 now = vcount(e), fresh = std::min<u64>(now - std::min(now, e.pad_read), 64);
    if (!fresh) { e.pad_read = now + 1; const u32 r = pad(e, p, 1, negative); K.sleep_until(u64(double(now + 1) * 1e6 / FPS) + 1, r); return r; }
    e.pad_read = now; n = std::min(n, u32(fresh)); pad(e, p, n, negative);
    for (u32 i = 0; i < n; i++) e.mem.write<u64>(p + i * 0x20, u64(double(now - (n - 1 - i)) * 1e6 / FPS)); // when each was
    return n;
}
static u32 touch(Env& e, u32 port, u32 p, u32 n) {
    if (port > 1 || !n || n > 64) return 0x80350001;
    auto& t = e.input.touch[port];
    for (u32 i = 0; i < n; i++, p += 0x90) {
        std::memset(e.mem.host(p, 0x90), 0, 0x90);
        u32 c = u32(std::min<size_t>(t.size(), port ? 4 : 6));
        e.mem.write<u64>(p, K.now()); e.mem.write<u32>(p + 12, c);
        for (u32 j = 0; j < c; j++) {
            u32 q = p + 16 + j * 16;
            e.mem.write<u8>(q, t[j].id); e.mem.write<u8>(q + 1, 128); e.mem.write<i16>(q + 2, t[j].x); e.mem.write<i16>(q + 4, t[j].y);
        }
    }
    return n;
}

void register_devices(Hle& h) {
    const char *D = "SceDisplay", *U = "SceDisplayUser", *C = "SceCtrl", *T = "SceTouch";
    h.add(U, "sceDisplaySetFrameBuf", set_fb); h.add(D, "_sceDisplaySetFrameBuf", set_fb);
    h.add(U, "sceDisplayGetFrameBuf", get_fb); h.add(D, "_sceDisplayGetFrameBuf", get_fb);
    h.add(U, "sceDisplayGetMaximumFrameBufResolution", +[](Env& e, Ptr<u32> w, Ptr<u32> h) { if (w) w.write(e, 960); if (h) h.write(e, 544); return 0u; });
    h.add(D, "sceDisplayGetVcount", +[](Env& e) { return u32(vcount(e) & 0xFFFF); });
    h.add(D, "sceDisplayGetPrimaryHead", +[](Env&) { return 0u; });
    h.add(D, "sceDisplayGetRefreshRate", +[](Env& e, Ptr<float> p) { p.write(e, float(FPS)); return 0u; });
    h.add(D, "sceDisplayRegisterVblankStartCallback", +[](Env& e, u32 id) -> u32 {
        auto c = K.callbacks.find(id); if (c == K.callbacks.end()) return err::INVALID_UID; if (c->second.each) return 0;
        u32 bad = 0; Thread* t = K.create_thread("each refresh", c->second.function, 64, 0x4000, 0, 0, bad); if (!t) return bad; c->second.each = t->uid; each_refresh(e, id, t->uid, vcount(e)); return 0; });
    h.add(D, "sceDisplayUnregisterVblankStartCallback", +[](Env& e, u32 id) -> u32 { auto c = K.callbacks.find(id); if (c == K.callbacks.end()) return err::INVALID_UID; c->second.each = 0; return 0; });
    h.add(D, "sceDisplayWaitVblankStart sceDisplayWaitVblankStartCB", +[](Env& e) { return wait_vblanks(e, 1); });
    h.add(D, "sceDisplayWaitSetFrameBuf sceDisplayWaitSetFrameBufCB", +[](Env& e) { return wait_since_shown(e, 1); });
    h.add(D, "sceDisplayWaitSetFrameBufMulti sceDisplayWaitSetFrameBufMultiCB", wait_since_shown);
    h.add(D, "sceDisplayWaitVblankStartMulti sceDisplayWaitVblankStartMultiCB", wait_vblanks);

    h.add(C, "sceCtrlSetSamplingMode sceCtrlSetSamplingModeExt", +[](Env&, u32) { return 0u; });
    h.add(C, "sceCtrlPeekBufferPositive sceCtrlPeekBufferPositive2 sceCtrlPeekBufferPositiveExt sceCtrlPeekBufferPositiveExt2", +[](Env& e, u32, u32 p, u32 n) { return pad(e, p, n, false); });
    h.add(C, "sceCtrlPeekBufferNegative sceCtrlPeekBufferNegative2", +[](Env& e, u32, u32 p, u32 n) { return pad(e, p, n, true); });
    // There's a fresh sample at each refresh of the screen. The "read" versions give those that haven't been read, as many as there's room for, and wait
    // for the next if there aren't any. (Odin Sphere goes by how many it's given to know how far to move things on.)
    h.add(C, "sceCtrlReadBufferPositive sceCtrlReadBufferPositive2 sceCtrlReadBufferPositiveExt sceCtrlReadBufferPositiveExt2", +[](Env& e, u32, u32 p, u32 n) { return read_pad(e, p, n, false); });
    h.add(C, "sceCtrlReadBufferNegative sceCtrlReadBufferNegative2", +[](Env& e, u32, u32 p, u32 n) { return read_pad(e, p, n, true); });
    static u32 sampling[2]; sampling[0] = sampling[1] = 0; // whether each panel is being looked at. It is, whatever the program says.
    h.add(T, "sceTouchSetSamplingState", +[](Env&, u32 port, u32 v) -> u32 { if (port > 1) return 0x80350001; sampling[port] = v; return 0; });
    h.add(T, "sceTouchGetSamplingState", +[](Env& e, u32 port, Ptr<u32> p) -> u32 { if (port > 1 || !p) return 0x80350001; p.write(e, sampling[port]); return 0; });
    h.add(T, "sceTouchEnableTouchForce sceTouchDisableTouchForce", +[](Env&, u32) { return 0u; });
    h.add(T, "sceTouchPeek sceTouchPeek2 sceTouchRead sceTouchRead2", touch);
    h.add(T, "sceTouchGetPanelInfo", +[](Env& e, u32 port, u32 p) -> u32 {
        if (port > 1) return 0x80350001;
        std::memset(e.mem.host(p, 0x30), 0, 0x30);
        const i16 f[8] = {0, 0, 1919, 1087, 0, 0, 1919, 1087}, b[8] = {0, 108, 1919, 889, 0, 0, 1919, 1087};
        std::memcpy(e.mem.host(p, 16), port ? b : f, 16); e.mem.write<u8>(p + 16, 1); e.mem.write<u8>(p + 17, 128); return 0; });
}
