// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pete Walton
// Feeds made-up finger movements to the Vita's gesture library and writes down what it makes of them. Nobody has to touch anything.
// Run on a real Vita as well as here, the two files can be compared: ux0:data/vitamink-gestures/results.txt
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/sysmodule.h>
#include <psp2/touch.h>
#include <cstdarg>
#include <initializer_list>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "screen.h"

extern "C" { // no header describes these
int sceSystemGestureInitializePrimitiveTouchRecognizer(void*); int sceSystemGestureFinalizePrimitiveTouchRecognizer(void);
int sceSystemGestureUpdatePrimitiveTouchRecognizer(const SceTouchData*, const SceTouchData*);
int sceSystemGestureGetPrimitiveTouchEventsCount(void); int sceSystemGestureGetPrimitiveTouchEventByIndex(unsigned, void*);
int sceSystemGestureCreateTouchRecognizer(void*, unsigned type, unsigned port, const int16_t* rect, const void* how);
int sceSystemGestureUpdateTouchRecognizer(void*); int sceSystemGestureGetTouchEventsCount(const void*); int sceSystemGestureGetTouchEventByIndex(const void*, unsigned, void*);
}
static SceUID file;
static void out(const char* f, ...) {
    char b[700]; va_list a; va_start(a, f); int n = vsnprintf(b, sizeof b - 1, f, a); va_end(a); b[n++] = '\n'; b[n] = 0;
    if (file >= 0) { sceIoWrite(file, b, n); }
    sceClibPrintf("%s", b);
}
static void hex(const char* name, const uint8_t* p, int n) { char b[400]; int k = 0; for (int i = 0; i < n; i++) k += snprintf(b + k, sizeof b - k, i % 4 == 3 ? "%02x " : "%02x", p[i]); out("%s %s", name, b); }

struct Finger { int id, x, y; };
static const unsigned KINDS[6] = {1, 1, 2, 4, 8, 16}; static const char* NAMES[6] = {"tap", "double", "drag", "hold", "pinch", "turn"};
alignas(16) static uint8_t recognizer[6][4096]; static uint64_t now; static int step_n, events, primitives;
static void step(const Finger* f, int n, int ms) {
    now += uint64_t(ms) * 1000; SceTouchData front, back; memset(&front, 0, sizeof front); memset(&back, 0, sizeof back); front.timeStamp = back.timeStamp = now; front.reportNum = n;
    for (int i = 0; i < n; i++) { front.report[i].id = f[i].id; front.report[i].force = 128; front.report[i].x = f[i].x; front.report[i].y = f[i].y; }
    sceKernelDelayThread(ms * 1000); // (in case it keeps its own time)
    int r = sceSystemGestureUpdatePrimitiveTouchRecognizer(&front, &back); if (r < 0) out("  update: %08x", r);
    step_n++; uint8_t e[256];
    if (primitives < 40) for (int i = 0, k = sceSystemGestureGetPrimitiveTouchEventsCount(); i < k; i++) { memset(e, 0xEE, sizeof e); if (sceSystemGestureGetPrimitiveTouchEventByIndex(i, e) >= 0) { char w[40]; snprintf(w, sizeof w, "  %d finger", step_n); hex(w, e, 96); primitives++; } }
    for (int k = 0; k < 6; k++) {
        r = sceSystemGestureUpdateTouchRecognizer(recognizer[k]); if (r < 0) out("  %s: update %08x", NAMES[k], r);
        for (int i = 0, c = sceSystemGestureGetTouchEventsCount(recognizer[k]); i < c; i++) {
            memset(e, 0xEE, sizeof e); if ((r = sceSystemGestureGetTouchEventByIndex(recognizer[k], i, e)) < 0) { out("  %s: event %08x", NAMES[k], r); continue; }
            events++; char w[40]; snprintf(w, sizeof w, "  %d %s", step_n, NAMES[k]); hex(w, e, 96);
        }
    }
}
static void part(const char* name) { out("%s", name); step_n = 0; for (int i = 0; i < 40; i++) step(nullptr, 0, 16); step_n = 0; }
static void one(int id, int x, int y, int x2, int y2, int steps, int ms) { for (int i = 0; i <= steps; i++) { Finger f{id, x + (x2 - x) * i / (steps ? steps : 1), y + (y2 - y) * i / (steps ? steps : 1)}; step(&f, 1, ms); } step(nullptr, 0, ms); }
static void two(int x, int y, int fx, int fy, int gx, int gy, int steps) { // both ends of a line, going from f to g
    for (int i = 0; i <= steps; i++) { int a = fx + (gx - fx) * i / steps, b = fy + (gy - fy) * i / steps; Finger f[2] = {{1, x - a, y - b}, {2, x + a, y + b}}; step(f, 2, 16); } Finger f{1, x - gx, y - gy}; step(&f, 1, 16); step(nullptr, 0, 16); }

int main() {
    screen_open(); screen_line("VitaminK gesture test"); screen_line("Please wait half a minute, and don't touch the screen.");
    sceIoMkdir("ux0:data", 0777); sceIoMkdir("ux0:data/vitamink-gestures", 0777); file = sceIoOpen("ux0:data/vitamink-gestures/results.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    int r = sceSysmoduleLoadModule(SCE_SYSMODULE_SYSTEM_GESTURE); out("module %08x", r); out("start %08x", sceSystemGestureInitializePrimitiveTouchRecognizer(nullptr)); now = 1000000;
    const int16_t rect[4] = {0, 0, 1919, 1087}; const uint8_t twice[16] = {2}; const uint64_t held[2] = {100, 0};
    for (int k = 0; k < 6; k++) { r = sceSystemGestureCreateTouchRecognizer(recognizer[k], KINDS[k], 0, rect, k == 1 ? static_cast<const void*>(twice) : k == 3 ? static_cast<const void*>(held) : nullptr); int used = 4096; while (used && !recognizer[k][used - 1]) used--; out("%s %08x uses %d", NAMES[k], r, used); }
    part("a tap"); one(1, 400, 300, 400, 300, 4, 16);
    part("two taps"); one(1, 400, 300, 400, 300, 3, 16); for (int i = 0; i < 5; i++) step(nullptr, 0, 16); one(2, 406, 304, 406, 304, 3, 16);
    part("two slow taps"); one(1, 400, 300, 400, 300, 3, 16); for (int i = 0; i < 12; i++) step(nullptr, 0, 50); one(2, 406, 304, 406, 304, 3, 16);
    part("a drag"); one(3, 500, 500, 900, 700, 20, 16);
    part("a slow crawl, to see how far counts"); one(3, 500, 500, 600, 500, 25, 16);
    part("a hold"); one(4, 800, 400, 800, 400, 40, 16);
    part("a long press, let go at 300, 600 and 1200 ms"); for (int n : {18, 37, 75}) { one(4, 800, 400, 800, 400, n, 16); for (int i = 0; i < 40; i++) step(nullptr, 0, 16); step_n = 0; }
    part("a pinch, outwards"); two(960, 544, 100, 0, 300, 0, 20);
    part("a pinch, inwards"); two(960, 544, 300, 0, 100, 0, 20);
    part("a quarter turn"); for (int i = 0; i <= 20; i++) { static const int c[21] = {200, 199, 198, 194, 190, 185, 178, 170, 162, 152, 141, 130, 118, 105, 91, 77, 62, 47, 31, 16, 0}; Finger f[2] = {{1, 960 - c[i], 544 - c[20 - i]}, {2, 960 + c[i], 544 + c[20 - i]}}; step(f, 2, 16); } step(nullptr, 0, 16);
    out("end %08x", sceSystemGestureFinalizePrimitiveTouchRecognizer()); out("%d events", events); if (file >= 0) sceIoClose(file);
    screen_line("Finished. The results are in"); screen_line("ux0:data/vitamink-gestures/results.txt"); screen_line("Press X to close.");
    for (SceCtrlData c; sceCtrlPeekBufferPositive(0, &c, 1) >= 0 && !(c.buttons & SCE_CTRL_CROSS);) sceKernelDelayThread(16000);
    sceKernelExitProcess(0);
}
