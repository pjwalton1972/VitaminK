// SPDX-License-Identifier: GPL-3.0-or-later
// Message boxes and the keyboard. The Vita draws these itself, over the program;
// here whoever's running the machine shows them (see Dialog in hle.h), so on a
// phone they're the phone's own. Also the sensors, cameras and so on.
#include "hle.h"
#include <algorithm>
#include <cmath>
#define K e.kernel
enum : u32 { BUSY = 0x80020401, NULL_PARAM = 0x80020402, NOT_RUNNING = 0x80020404, NOT_FINISHED = 0x80020410, NOT_IN_USE = 0x80020411, IME_PARAM = 0x80102001, MSG_PARAM = 0x80100A01 };

static std::string from_utf16(Env& e, u32 p, u32 max = 4096) {
    std::string s;
    for (u32 i = 0; p && i < max; i++) {
        u32 c = e.mem.read<u16>(p + i * 2); if (!c) break;
        if (c >= 0xD800 && c < 0xDC00) if (u32 d = e.mem.read<u16>(p + i * 2 + 2); d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i++; }
        if (c < 0x80) s += char(c);
        else if (c < 0x800) { s += char(0xC0 | c >> 6); s += char(0x80 | (c & 63)); }
        else if (c < 0x10000) { s += char(0xE0 | c >> 12); s += char(0x80 | (c >> 6 & 63)); s += char(0x80 | (c & 63)); }
        else { s += char(0xF0 | c >> 18); s += char(0x80 | (c >> 12 & 63)); s += char(0x80 | (c >> 6 & 63)); s += char(0x80 | (c & 63)); }
    }
    return s;
}
static void to_utf16(Env& e, u32 p, const std::string& s, u32 max) { // `max` characters, and then the end mark
    u32 n = 0;
    for (size_t i = 0; i < s.size();) {
        u8 b = u8(s[i++]); u32 c = b, more = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : b >= 0xC0 ? 1 : 0; if (more) c = b & (0x3F >> more);
        while (more-- && i < s.size()) c = c << 6 | (u8(s[i++]) & 63);
        if (n + (c > 0xFFFF) >= max) break;
        if (c > 0xFFFF) { c -= 0x10000; e.mem.write<u16>(p + n++ * 2, u16(0xD800 + (c >> 10))); e.mem.write<u16>(p + n++ * 2, u16(0xDC00 + (c & 1023))); } else e.mem.write<u16>(p + n++ * 2, u16(c));
    }
    e.mem.write<u16>(p + n * 2, 0);
}
static u32 open(Env& e, Dialog d) { static u64 ids = 0; d.id = ++ids; e.dialog = std::move(d); if (e.on_dialog) e.on_dialog(e.dialog); return 0; }
static u32 status(Env& e, Dialog::Kind k) { return e.dialog.kind != k ? 0 : e.dialog.done ? 2 : 1; }
static u32 term(Env& e, Dialog::Kind k) { if (e.dialog.kind != k) return NOT_IN_USE; if (!e.dialog.done) return NOT_FINISHED; e.dialog = {}; return 0; }
static u32 abort_dialog(Env& e, Dialog::Kind k) { if (e.dialog.kind != k) return NOT_IN_USE; if (e.dialog.done) return NOT_RUNNING; e.dialog.done = true; e.dialog.button = 0; e.dialog.aborted = true; return 0; }

static u32 ime_open(Env& e, u32 p) {
    if (!p) return NULL_PARAM;
    if (e.dialog.kind) return BUSY;
    auto w = [&](u32 o) { return e.mem.read<u32>(p + o); };
    // sdk 0, method 4, languages 8, forced 16, type 20, option 24, filter 28, mode 32, box 36, title 40, longest 44, first text 48, buffer 52
    Dialog d; d.kind = Dialog::Keyboard; d.input = w(20); d.multiline = w(24) & 1; d.cancel = w(32) == 1; d.password = w(36) == 1;
    d.title = from_utf16(e, w(40), 128); d.max = w(44); d.text = from_utf16(e, w(48), 2048); d.buffer = w(52);
    if (!d.buffer || !d.max || d.max > 2048) return IME_PARAM;
    return open(e, d);
}
// The keyboard that stays within a program's own picture. Each thing that happens is told to the program by a call to its own function, from within
// sceImeUpdate. Here it's the same keyboard as the other, which says everything that was typed at once and is then closed.
enum ImeEvent : u32 { Opened, Typed, Caret, Resized, Closed, Entered };
struct Ime { u32 handler = 0, arg = 0, work = 0, buffer = 0, code = 0; u64 id = 0; std::vector<u32> tell; bool told = false; };
static Ime ime;
static u32 ime_start(Env& e, u32 p) {
    if (!p) return 0x80100702;
    if (ime.handler || e.dialog.kind) return 0x80100700;
    auto w = [&](u32 o) { return e.mem.read<u32>(p + o); };
    // sdk 0, method 4, languages 8, forced 16, type 20, option 24, work 28, argument 32, handler 36, filter 40, first text 44, longest 48, buffer 52, Enter's name 56
    Dialog d; d.kind = Dialog::Keyboard; d.input = w(20); d.multiline = w(24) & 1; d.cancel = true; d.max = w(48); d.text = from_utf16(e, w(44), 2048); d.buffer = w(52);
    if (!d.buffer || !d.max || d.max > 2048 || !w(28) || !w(36)) return 0x80100703;
    Ime n; n.work = w(28); n.arg = w(32); n.handler = w(36); n.buffer = d.buffer; n.code = ime.code; n.tell = {Opened}; to_utf16(e, d.buffer, d.text, d.max);
    if (!n.code) { // pop {r0, r1, r3, ip}; blx ip; pop {r3, lr}; mov r0, #0; bx lr
        n.code = e.mem.allocate(0x1000, "keyboard callbacks"); if (!n.code) return 0x80100704;
        const u32 code[] = {0xE8BD100B, 0xE12FFF3C, 0xE8BD4008, 0xE3A00000, 0xE12FFF1E}; std::memcpy(e.mem.host(n.code, sizeof code), code, sizeof code); e.cpu.invalidate(n.code, sizeof code);
    }
    open(e, d); n.id = e.dialog.id; ime = n; return 0;
}
static u32 ime_update(Env& e) {
    if (!ime.handler) return 0x80100701;
    if (!ime.told && e.dialog.id == ime.id && e.dialog.done) { ime.told = true; if (e.dialog.button) ime.tell.insert(ime.tell.end(), {Typed, Entered}); ime.tell.push_back(Closed); e.dialog = {}; }
    if (ime.tell.empty()) return 0;
    const u32 what = ime.tell.front(), at = ime.work; ime.tell.erase(ime.tell.begin()); std::memset(e.mem.host(at, 44), 0, 44); e.mem.write<u32>(at, what);
    if (what == Opened) { e.mem.write<u32>(at + 8, 544 - 216); e.mem.write<u32>(at + 12, 960); e.mem.write<u32>(at + 16, 216); } // where it is: across the bottom
    if (what == Typed) { u32 n = 0; while (e.mem.read<u16>(ime.buffer + n * 2)) n++; e.mem.write<u32>(at + 12, n); e.mem.write<u32>(at + 16, ime.buffer); e.mem.write<u32>(at + 24, n); }
    auto& r = e.cpu.regs(); r[13] -= 24; const u32 s[] = {ime.arg, at, 0, ime.handler, 0, r[14]}; for (u32 i = 0; i < 6; i++) e.mem.write<u32>(r[13] + i * 4, s[i]);
    r[14] = ime.code; return 0;
}
static u32 ime_close(Env& e) { if (!ime.handler) return 0x80100701; if (!ime.told && e.dialog.id == ime.id) e.dialog = {}; const u32 code = ime.code; ime = {}; ime.code = code; return 0; }
static u32 ime_result(Env& e, Ptr<u32> r) {
    Dialog& d = e.dialog; if (d.kind != Dialog::Keyboard) return NOT_IN_USE;
    if (!d.done) return NOT_FINISHED;
    if (!r) return NULL_PARAM;
    r.write(e, d.aborted ? 2 : 0); r.write(e, d.button ? 2 : 1, 1); return 0;
}
static u32 msg_open(Env& e, u32 p) {
    if (!p) return NULL_PARAM;
    if (e.dialog.kind) return BUSY;
    // sdk 0, common 4 (76 bytes), mode 80, user message 84, system 88, error 92, progress 96
    Dialog d; d.kind = Dialog::Message; d.mode = e.mem.read<u32>(p + 80); u32 q = d.mode >= 1 && d.mode <= 4 ? e.mem.read<u32>(p + 80 + d.mode * 4) : 0; if (!q) return MSG_PARAM;
    auto system = [&](u32 t) { switch (t) {
        case 1: case 5: d.text = "Please wait."; break; case 6: d.text = "Please wait."; d.buttons = {"Cancel"}; d.ids = {0}; break;
        case 2: d.text = "There isn't enough free space on the memory card."; break; case 3: d.text = "Move away from anything magnetic, then turn the console about in the air."; break;
        case 7: case 8: d.text = "There's no memory card."; break; case 100: d.text = "The microphone has to be turned on."; break; case 101: case 102: d.text = "This needs Wi-Fi."; break; case 103: d.text = "There's nothing here yet."; break; default: d.text = "The program has a message, but it doesn't say what."; }
        if (t != 1 && t != 5 && t != 6) { d.buttons = {"OK"}; d.ids = {1}; } };
    if (d.mode == 1) {
        u32 b = e.mem.read<u32>(q), t = e.mem.read<u32>(q + 4), x = e.mem.read<u32>(q + 8); d.text = t ? e.mem.cstr(t) : "";
        switch (b) {
        case 0: d.buttons = {"OK"}; d.ids = {1}; break; case 1: d.buttons = {"Yes", "No"}; d.ids = {1, 2}; break; case 2: break;
        case 3: d.buttons = {"OK", "Cancel"}; d.ids = {1, 0}; break; case 4: d.buttons = {"Cancel"}; d.ids = {0}; break;
        case 5: for (u32 i = 0; i < 3 && x; i++) if (u32 s = e.mem.read<u32>(x + i * 8)) { d.buttons.push_back(e.mem.cstr(s)); d.ids.push_back(i + 1); } break;
        default: return MSG_PARAM;
        }
    } else if (d.mode == 2) system(e.mem.read<u32>(q));
    else if (d.mode == 3) { d.text = fmt("An error has occurred.\n(%08X)", e.mem.read<u32>(q)); d.buttons = {"OK"}; d.ids = {1}; }
    else { u32 t = e.mem.read<u32>(q + 44); if (t) d.text = e.mem.cstr(t); else system(e.mem.read<u32>(q + 4)); d.buttons.clear(); d.ids.clear(); d.progress = 0; }
    return open(e, d);
}
static u32 msg_result(Env& e, Ptr<u32> r) {
    Dialog& d = e.dialog; if (d.kind != Dialog::Message) return NOT_IN_USE;
    if (!d.done) return NOT_FINISHED;
    if (!r) return NULL_PARAM;
    r.write(e, d.mode); r.write(e, d.aborted ? 2 : 0, 1);
    r.write(e, d.button && d.button <= int(d.ids.size()) ? d.ids[size_t(d.button - 1)] : 0, 2);
    if (d.button && d.button <= int(d.ids.size()) && !d.ids[size_t(d.button - 1)]) r.write(e, 1, 1); // cancelled
    return 0;
}
void answer_dialog(Env& e, u64 id, int button, const std::string& text) {
    Dialog& d = e.dialog; if (d.id != id || !d.kind || d.done) return;
    d.done = true; d.button = button;
    // Most programs ask for a keyboard that can't be refused, and may not know what to do if it is (Root Letter never asks again). There, what it began with stands.
    if (d.kind == Dialog::Keyboard && !button && !d.cancel) { d.button = 1; try { to_utf16(e, d.buffer, d.text, d.max); } catch (const GuestFault&) { d.button = 0; } return; }
    if (d.kind == Dialog::Keyboard && button) try { to_utf16(e, d.buffer, text, d.max); } catch (const GuestFault&) { d.button = 0; }
}

// Which way it's held: q turns the Vita's own directions (right, up and out of the screen) into the room's, where y is up and z comes towards whoever's holding it. Upright is no turn at all. It's
// followed from how fast it's turning, and put right, a little at a time, by which way is down; which way it faces is reckoned from
// where it was at the start. All of this is as a real Vita has it (tests/questions).
struct Motion { float q[4] = {0, 0, 0, 1}; bool known = false; u64 at = 0; };
static Motion& motion(Env& e) { if (!e.motion) e.motion = std::make_shared<Motion>(); return *std::static_pointer_cast<Motion>(e.motion); }
static void times(const float* a, const float* b, float* o) { // x, y, z, w
    const float r[4] = {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0], a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
    const float n = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2] + r[3] * r[3]); for (int i = 0; i < 4; i++) o[i] = r[i] / (n > 0 ? n : 1);
}
static void follow(Env& e) {
    Motion& m = motion(e); const float* a = e.input.accel; const float n = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); const u64 now = K.now(); const float dt = std::min(float(now - m.at) / 1e6f, .1f); m.at = now;
    const float up[3] = {n > .1f ? -a[0] / n : 0, n > .1f ? -a[1] / n : 0, n > .1f ? -a[2] / n : 1};
    if (!m.known) { // the shortest turn that puts up where it is
        m.known = true; if (up[1] < -.999f) { const float over[4] = {1, 0, 0, 0}; std::memcpy(m.q, over, 16); return; }
        const float t[4] = {-up[2], 0, up[0], 1 + up[1]}, none[4] = {0, 0, 0, 1}; times(t, none, m.q); return;
    }
    const float* q = m.q; const float v[3] = {2 * (q[0] * q[1] + q[3] * q[2]), 1 - 2 * (q[0] * q[0] + q[2] * q[2]), 2 * (q[1] * q[2] - q[3] * q[0])}; // where up should be, as seen from the Vita
    const float pull = n > .7f && n < 1.3f ? 2.f : 0; // (not while it's being shaken)
    const float w[3] = {e.input.gyro[0] + pull * (up[1] * v[2] - up[2] * v[1]), e.input.gyro[1] + pull * (up[2] * v[0] - up[0] * v[2]), e.input.gyro[2] + pull * (up[0] * v[1] - up[1] * v[0])};
    const float turn[4] = {w[0] * dt / 2, w[1] * dt / 2, w[2] * dt / 2, 1}; times(m.q, turn, m.q);
}
static u32 facing(Env& e, u32 p) { // which of its sides is up
    const float* a = e.input.accel; int most = 0; for (int i = 1; i < 3; i++) if (std::fabs(a[i]) > std::fabs(a[most])) most = i;
    for (int i = 0; i < 3; i++) e.mem.write<float>(p + u32(i) * 4, i != most ? 0.f : a[i] < 0 ? 1.f : -1.f);
    return 0;
}
static void sensors(Env& e, u32 p) { // the first 24 bytes of both structures' readings, lying flat and still unless we're told otherwise
    for (u32 i = 0; i < 3; i++) { e.mem.write<float>(p + i * 4, e.input.accel[i]); e.mem.write<float>(p + 12 + i * 4, e.input.gyro[i]); }
}

void register_dialogs(Hle& h) {
    const char *C = "SceCommonDialog", *H = "SceHid", *M = "SceMotion", *P = "SceCamera", *A = "SceAudioIn";
    h.add(C, "sceCommonDialogUpdate sceCommonDialogSetConfigParam", +[](Env&, u32) { return 0u; });
    h.add(C, "sceCommonDialogIsRunning", +[](Env& e) { return u32(e.dialog.kind != Dialog::None); });
    h.add(C, "sceImeDialogInit", ime_open); h.add(C, "sceImeDialogGetResult", ime_result);
    h.add(C, "sceImeDialogGetStatus", +[](Env& e) { return status(e, Dialog::Keyboard); }); h.add(C, "sceImeDialogTerm", +[](Env& e) { return term(e, Dialog::Keyboard); }); h.add(C, "sceImeDialogAbort", +[](Env& e) { return abort_dialog(e, Dialog::Keyboard); });
    ime = {}; h.add("SceIme", "sceImeOpen", ime_start); h.add("SceIme", "sceImeUpdate", ime_update); h.add("SceIme", "sceImeClose", ime_close); h.add("SceIme", "sceImeSetCaret sceImeSetPreeditGeometry", +[](Env&, u32) { return u32(ime.handler ? 0 : 0x80100701); });
    h.add("SceIme", "sceImeSetText", +[](Env& e, u32 p, u32 n) -> u32 { if (!ime.handler) return 0x80100701; if (!p) return 0x80100702; if (e.dialog.id == ime.id) e.dialog.text = from_utf16(e, p, n); return 0; });
    h.add(C, "sceMsgDialogInit", msg_open); h.add(C, "sceMsgDialogGetResult", msg_result);
    h.add(C, "sceMsgDialogGetStatus", +[](Env& e) { return status(e, Dialog::Message); }); h.add(C, "sceMsgDialogTerm", +[](Env& e) { return term(e, Dialog::Message); }); h.add(C, "sceMsgDialogAbort", +[](Env& e) { return abort_dialog(e, Dialog::Message); });
    h.add(C, "sceMsgDialogClose", +[](Env& e) -> u32 { if (e.dialog.kind != Dialog::Message) return NOT_IN_USE; if (e.dialog.done) return NOT_RUNNING; e.dialog.done = true; return 0; });
    h.add(C, "sceMsgDialogProgressBarSetValue", +[](Env& e, u32, u32 v) -> u32 { if (e.dialog.kind != Dialog::Message) return NOT_RUNNING; e.dialog.progress = int(std::min(v, 100u)); return 0; });
    h.add(C, "sceMsgDialogProgressBarInc", +[](Env& e, u32, u32 v) -> u32 { if (e.dialog.kind != Dialog::Message) return NOT_RUNNING; e.dialog.progress = std::min(e.dialog.progress + int(std::min(v, 100u)), 100); return 0; });
    h.add(C, "sceMsgDialogProgressBarSetMsg", +[](Env& e, u32, Str s) -> u32 { if (e.dialog.kind != Dialog::Message) return NOT_RUNNING; e.dialog.text = s.get(e); return 0; });
    h.add("SceAppUtil", "sceAppUtilLaunchWebBrowser", +[](Env& e, u32 p) -> u32 { // web page: a mode, then the address
        u32 s = p ? e.mem.read<u32>(p + 4) : 0; if (!s) return 0x80100600; e.open_page = e.mem.cstr(s); logf(Log::Info, "asked to open %s", e.open_page.c_str()); return 0; });

    // Nothing is plugged in, and nobody is told otherwise.
    h.add(H, "sceHidKeyboardEnumerate sceHidMouseEnumerate sceHidControllerEnumerate sceHidConsumerControlEnumerate sceHidKeyboardRead sceHidKeyboardPeek sceHidKeyboardClear sceHidMouseRead sceHidControllerRead sceHidConsumerControlRead", +[](Env&) { return 0u; });
    h.add("SceCtrl", "sceCtrlSetLightBar sceCtrlSetActuator", +[](Env&) { return 0u; });

    h.add(M, "sceMotionStartSampling sceMotionStopSampling sceMotionMagnetometerOn sceMotionMagnetometerOff sceMotionSetGyroBiasCorrection", +[](Env&) { return 0u; });
    h.add(M, "sceMotionReset", +[](Env& e) { motion(e).known = false; return 0u; });
    h.add(M, "sceMotionRotateYaw", +[](Env& e, float by) { follow(e); const float t[4] = {0, std::sin(by / 2), 0, std::cos(by / 2)}; times(t, motion(e).q, motion(e).q); return 0u; });
    h.add(M, "sceMotionGetBasicOrientation", +[](Env& e, u32 p) -> u32 { return p ? facing(e, p) : 0x80360200; });
    h.add(M, "sceMotionSetTiltCorrection", +[](Env&, u32) { return 0u; });
    h.add(M, "sceMotionGetTiltCorrection sceMotionGetGyroBiasCorrection sceMotionGetMagnetometerState", +[](Env&) { return 0u; });
    h.add(M, "sceMotionGetSensorState", +[](Env& e, u32 p, u32 n) -> u32 {
        if (!p || !n || n > 64) return 0x80360200;
        static u32 count = 0;
        for (u32 i = 0; i < n; i++) { u32 q = p + i * 64; std::memset(e.mem.host(q, 64), 0, 64); sensors(e, q); e.mem.write<u32>(q + 36, u32(K.now())); e.mem.write<u32>(q + 40, count++); e.mem.write<u64>(q + 48, K.now()); }
        return 0; });
    h.add(M, "sceMotionGetState", +[](Env& e, u32 p) -> u32 {
        if (!p) return 0x80360200;
        std::memset(e.mem.host(p, 248), 0, 248); e.mem.write<u32>(p, u32(K.now())); e.mem.write<u64>(p + 0xC8, K.now());
        for (u32 i = 0; i < 3; i++) { e.mem.write<float>(p + 4 + i * 4, e.input.accel[i]); e.mem.write<float>(p + 16 + i * 4, e.input.gyro[i]); }
        facing(e, p + 0xBC); follow(e); const float *q = motion(e).q, x = q[0], y = q[1], z = q[2], w = q[3]; for (u32 i = 0; i < 4; i++) e.mem.write<float>(p + 0x28 + i * 4, q[i]);
        const float turn[16] = {1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y), 0, 2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x), 0, 2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y), 0, 0, 0, 0, 1};
        for (u32 i = 0; i < 16; i++) { e.mem.write<float>(p + 0x38 + i * 4, turn[i]); e.mem.write<float>(p + 0x78 + i * 4, i % 5 ? 0.f : 1.f); } // (the second's for the compass, which is off)
        return 0; });

    static u32 deadband = 1; static float threshold = 0;
    h.add(M, "sceMotionSetDeadband", +[](Env&, u32 v) { deadband = v != 0; return 0u; }); h.add(M, "sceMotionGetDeadband", +[](Env&) { return deadband; });
    h.add(M, "sceMotionSetAngleThreshold", +[](Env&, float v) -> u32 { if (!(v >= 0 && v <= 45)) return 0x80360200; threshold = v; return 0; }); h.add(M, "sceMotionGetAngleThreshold", +[](Env&) { return threshold; });

    // There's no camera.
    for (const char* n : {"Saturation", "Brightness", "Contrast", "Sharpness", "Reverse", "Effect", "EV", "Zoom", "AntiFlicker", "ISO", "Gain", "WhiteBalance", "Backlight", "Nightmode", "ExposureCeiling", "AutoControlHold", "ImageQuality", "NoiseReduction", "SharpnessOff"})
        h.add(P, (std::string("sceCameraGet") + n + " sceCameraSet" + n).c_str(), +[](Env&) { return 0x802E0004u; });
    h.add(P, "sceCameraOpen", +[](Env&) { return 0x802E0010u; });
    h.add(P, "sceCameraGetDeviceLocation", +[](Env&, u32, u32) { return 0x802E0004u; });
    h.add(P, "sceCameraClose sceCameraStart sceCameraStop sceCameraRead", +[](Env&) { return 0x802E0004u; });
    h.add(P, "sceCameraIsActive", +[](Env&) { return 0u; });

    // The microphone hears nothing, at the right speed.
    static u32 mic_len, mic_rate; static u64 mic_ends;
    h.add(A, "sceAudioInOpenPort", +[](Env& e, u32, u32 len, u32 rate, u32) -> u32 { if (!len || !rate) return 0x80260106; mic_len = len; mic_rate = rate; mic_ends = K.now(); return 0; });
    h.add(A, "sceAudioInReleasePort", +[](Env&, u32) { mic_len = 0; return 0u; });
    h.add(A, "sceAudioInInput", +[](Env& e, u32, u32 p) -> u32 { if (!mic_len) return 0x80260101; std::memset(e.mem.host(p, mic_len * 2), 0, mic_len * 2); mic_ends = std::max(mic_ends, K.now()) + u64(mic_len) * 1000000 / mic_rate; K.sleep_until(mic_ends, 0); return 0; });
    h.add(A, "sceAudioInGetAdopt sceAudioInGetStatus sceAudioInGetInput sceAudioInSelectInput sceAudioInSetMute", +[](Env&, u32) { return 0u; });
}
