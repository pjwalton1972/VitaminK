// SPDX-License-Identifier: GPL-3.0-or-later
// A demonstration, for the emulator and a real Vita: shows every button, both
// sticks and both touch panels, and plays a note for each of the four shapes.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <psp2/audioout.h>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/touch.h>
#include "../selftest/font8x8.h"

typedef unsigned Px; // A B G R
static Px *page[2], *fb; static const int W = 960, H = 544;
static volatile unsigned held; static volatile bool running = true;
static void rect(int x, int y, int w, int h, Px c) { for (int j = y < 0 ? 0 : y; j < y + h && j < H; j++) for (int i = x < 0 ? 0 : x; i < x + w && i < W; i++) fb[j * W + i] = c; }
static void disc(float cx, float cy, float r, Px c) { // soft-edged
    for (int y = fmaxf(0, cy - r - 1); y < fminf(H, cy + r + 2); y++) for (int x = fmaxf(0, cx - r - 1); x < fminf(W, cx + r + 2); x++) {
        float a = r + .5f - sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy)); if (a <= 0) continue; if (a > 1) a = 1;
        Px o = fb[y * W + x], n = 0; for (int s = 0; s < 24; s += 8) n |= (Px)((c >> s & 255) * a + (o >> s & 255) * (1 - a)) << s; fb[y * W + x] = n | 0xFF000000; }
}
static void text(int x, int y, int k, Px c, const char* s) {
    for (; *s; s++, x += 8 * k) for (int j = 0; j < 8; j++) for (int i = 0; i < 8; i++) if (font8x8[(unsigned char)*s * 8 + j] & (128 >> i)) rect(x + i * k, y + j * k, k, k, c);
}
static void centred(int x, int y, int k, Px c, const char* s) { text(x - (int)strlen(s) * 4 * k, y - 4 * k, k, c, s); }

static int music(SceSize, void*) {
    static short b[512 * 2]; int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, 512, 48000, SCE_AUDIO_OUT_MODE_STEREO);
    static const unsigned key[4] = {SCE_CTRL_CROSS, SCE_CTRL_CIRCLE, SCE_CTRL_SQUARE, SCE_CTRL_TRIANGLE}; static const float hz[4] = {261.63f, 329.63f, 392.f, 523.25f};
    float ph[4] = {}, amp[4] = {};
    while (running) {
        for (int i = 0; i < 512; i++) {
            float v = 0; for (int n = 0; n < 4; n++) { float want = held & key[n] ? 1 : 0; amp[n] += (want - amp[n]) * (want > amp[n] ? .01f : .0006f); ph[n] += hz[n] / 48000; if (ph[n] >= 1) ph[n] -= 1; float p = ph[n] * 6.2831853f; v += amp[n] * (sinf(p) + .3f * sinf(2 * p) + .1f * sinf(3 * p)); }
            b[i * 2] = b[i * 2 + 1] = (short)(v * 4500);
        }
        sceAudioOutOutput(port, b);
    }
    sceAudioOutReleasePort(port); return 0;
}
static const Px INK = 0xFFF0E8E0, DIM = 0xFF5A4A40, ON = 0xFF3C9CFF;
static void key(int x, int y, int r, const char* s, unsigned bit) { bool d = held & bit; disc(x, y, r, d ? ON : DIM); centred(x, y, 2, INK, s); }
static void bar(int x, int y, int w, const char* s, unsigned bit) { bool d = held & bit; rect(x - w / 2, y - 14, w, 28, d ? ON : DIM); centred(x, y, 2, INK, s); }

int main() {
    int blk = sceKernelAllocMemBlock("screen", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 0x400000, nullptr); sceKernelGetMemBlockBase(blk, (void**)&page[0]); page[1] = page[0] + W * H + 1024 - (W * H) % 1024;
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG); sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START); sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
    int th = sceKernelCreateThread("music", music, 0x10000100 - 20, 0x10000, 0, 0, nullptr); sceKernelStartThread(th, 0, nullptr);
    float bx = 300, by = 200, vx = 3.1f, vy = 2.3f; int frame = 0, fps = 0, count = 0; SceUInt64 since = sceKernelGetProcessTimeWide();
    for (;; frame++) {
        SceCtrlData c; sceCtrlPeekBufferPositive(0, &c, 1); held = c.buttons;
        if ((held & (SCE_CTRL_START | SCE_CTRL_SELECT)) == (SCE_CTRL_START | SCE_CTRL_SELECT)) break;
        SceTouchData t[2]; memset(t, 0, sizeof t); sceTouchPeek(0, &t[0], 1); sceTouchPeek(1, &t[1], 1);
        fb = page[frame & 1];
        for (int y = 0; y < H; y++) { Px g = 0xFF000000 | (40 + y / 14) << 16 | (22 + y / 30) << 8 | 24; for (int x = 0; x < W; x++) fb[y * W + x] = g; }
        bx += vx; by += vy; if (bx < 60 || bx > W - 60) vx = -vx; if (by < 60 || by > H - 60) vy = -vy;
        disc(bx, by, 46, 0xFF46342C); centred((int)bx, (int)by, 5, 0xFF7A5C48, "K");
        centred(W / 2, 36, 4, INK, "VitaminK"); centred(W / 2, 70, 2, 0xFFB8A090, "Press, touch, and listen");
        bar(110, 40, 160, "L", SCE_CTRL_LTRIGGER); bar(W - 110, 40, 160, "R", SCE_CTRL_RTRIGGER);
        key(150, 170, 26, "", SCE_CTRL_UP); key(150, 270, 26, "", SCE_CTRL_DOWN); key(100, 220, 26, "", SCE_CTRL_LEFT); key(200, 220, 26, "", SCE_CTRL_RIGHT);
        for (int j = 0; j < 10; j++) { int k = j * 2 + 1; rect(150 - j, 164 + j, k, 1, INK); rect(150 - j, 275 - j, k, 1, INK); rect(94 + j, 220 - j, 1, k, INK); rect(205 - j, 220 - j, 1, k, INK); }
        int rx = W - 150; key(rx, 170, 26, "", SCE_CTRL_TRIANGLE); key(rx, 270, 26, "X", SCE_CTRL_CROSS); key(rx - 50, 220, 26, "", SCE_CTRL_SQUARE); key(rx + 50, 220, 26, "O", SCE_CTRL_CIRCLE);
        for (int j = 0; j < 16; j++) rect(rx - j * 2 / 3, 160 + j, j * 4 / 3 + 1, 1, INK); // a triangle
        rect(rx - 60, 210, 20, 20, INK); rect(rx - 57, 213, 14, 14, held & SCE_CTRL_SQUARE ? ON : DIM);
        disc(150, 400, 58, DIM); disc(150 + (c.lx - 128) * .4f, 400 + (c.ly - 128) * .4f, 30, INK); disc(rx, 400, 58, DIM); disc(rx + (c.rx - 128) * .4f, 400 + (c.ry - 128) * .4f, 30, INK);
        bar(W / 2 - 70, 500, 120, "SELECT", SCE_CTRL_SELECT); bar(W / 2 + 70, 500, 120, "START", SCE_CTRL_START);
        for (int p = 1; p >= 0; p--) for (unsigned i = 0; i < t[p].reportNum; i++) { float x = t[p].report[i].x / 2.f, y = t[p].report[i].y / 2.f; disc(x, y, 34, p ? 0xFF60C060 : 0xFFE0A040); centred((int)x, (int)y, 1, 0xFF000000, p ? "REAR" : "FRONT"); }
        char s[64]; snprintf(s, sizeof s, "%d frames a second   frame %d", fps, frame); centred(W / 2, 460, 1, 0xFFB8A090, s); centred(W / 2, 474, 1, 0xFFB8A090, "Select and Start together to leave");
        SceDisplayFrameBuf f = {sizeof f, fb, (unsigned)W, SCE_DISPLAY_PIXELFORMAT_A8B8G8R8, (unsigned)W, (unsigned)H}; sceDisplaySetFrameBuf(&f, SCE_DISPLAY_SETBUF_NEXTFRAME); sceDisplayWaitVblankStart(); count++;
        SceUInt64 now = sceKernelGetProcessTimeWide(); if (now - since >= 1000000) { fps = (int)((SceUInt64)count * 1000000 / (now - since) + .5); count = 0; since = now; }
    }
    running = false; sceKernelWaitThreadEnd(th, nullptr, nullptr); return 0;
}
