// SPDX-License-Identifier: GPL-3.0-or-later
// Just enough of a text screen. Two columns; the newest line pushes out the oldest.
#pragma once
#include <cstring>
#include <psp2/display.h>
#include <psp2/kernel/sysmem.h>
#include "font8x8.h"
static unsigned* fb;
static void screen_open() {
    int b = sceKernelAllocMemBlock("screen", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 0x200000, nullptr);
    sceKernelGetMemBlockBase(b, (void**)&fb); memset(fb, 0, 960 * 544 * 4);
    SceDisplayFrameBuf f = {sizeof f, fb, 960, SCE_DISPLAY_PIXELFORMAT_A8B8G8R8, 960, 544};
    sceDisplaySetFrameBuf(&f, SCE_DISPLAY_SETBUF_NEXTFRAME);
}
static void screen_line(const char* s) {
    static int row = 0;
    if (row == 106) { // full: start the page again
        memset(fb, 0, 960 * 544 * 4); row = 0; }
    int x0 = row / 53 * 480 + 4, y0 = row % 53 * 10 + 6; row++;
    unsigned c = !strncmp(s, "FAIL", 4) ? 0xFF4040FF : !strncmp(s, "PASS", 4) ? 0xFF60E060 : !strncmp(s, "SEEN", 4) ? 0xFFE0C080 : 0xFFFFFFFF;
    for (int i = 0; s[i] && i < 59; i++)
        for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++)
            if (font8x8[(unsigned char)s[i] * 8 + y] & (128 >> x)) fb[(y0 + y) * 960 + x0 + i * 8 + x] = c;
}
