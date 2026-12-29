// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pete Walton
// Text through the Vita's two font libraries: a page of it on the screen, and the measurements in a file, so that
// a real Vita's can be put beside ours. Results go to ux0:data/vitamink-text/results.txt.
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/pgf.h>
#include <psp2/pvf.h>
#include <psp2/sysmodule.h>
#include "screen.h"
static std::string report; static int passed, failed; static unsigned char page[960 * 544];
static void out(const char* f, ...) { char b[400]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); report += b; report += "\n"; sceClibPrintf("%s\n", b); }
static void check(const char* what, bool ok) { ok ? passed++ : failed++; out("%s %s", ok ? "PASS" : "FAIL", what); }
static void* get(void*, unsigned n) { return malloc(n); }
static void* again(void*, void* p, unsigned n) { return realloc(p, n); }
static void give(void*, void* p) { free(p); }
static unsigned next(const char*& s) { unsigned c = (unsigned char)*s++; if (c < 0x80) return c; int n = c >= 0xE0 ? 2 : 1; c &= n == 2 ? 15 : 31; while (n--) c = c << 6 | ((unsigned char)*s++ & 63); return c; }
static const unsigned letters[] = {'A', 'g', 'j', '.', ' ', 0xE9, 0x3042, 0x6F22, 0xD55C};
static unsigned ink(int w, int h) { unsigned n = 0; for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) n += page[y * 960 + x]; return n; }

static void pvf() {
    ScePvfInitRec r{}; r.maxNumFonts = 8; r.allocFunc = get; r.reallocFunc = again; r.freeFunc = give; ScePvfError e = 0; auto lib = scePvfNewLib(&r, &e); check("pvf: open the library", lib && !e); if (!lib) return;
    scePvfSetEM(lib, 72.f / (10.125f * 128)); scePvfSetResolution(lib, 128, 128);
    int n = scePvfGetNumFontList(lib, &e); out("SEEN pvf fonts %d", n); static ScePvfFontStyleInfo all[64]; if (n > 64) n = 64; scePvfGetFontList(lib, all, n);
    for (int i = 0; i < n; i++) out("SEEN pvf %d: %s, %s, %s, weight %g, family %d style %d.%d language %d region %d country %d", i, (char*)all[i].fileName, (char*)all[i].fontName, (char*)all[i].styleName, all[i].weight, all[i].familyCode, all[i].style, all[i].subStyle, all[i].languageCode, all[i].regionCode, all[i].countryCode);
    int y = 40;
    for (int lang = 0; lang <= 5; lang++) {
        ScePvfFontStyleInfo s{}; s.languageCode = lang; int i = scePvfFindOptimumFont(lib, &s, &e); out("SEEN pvf best for language %d: %d, error %x", lang, i, (unsigned)e); if (i < 0) continue;
        auto f = scePvfOpen(lib, i, 1, &e); if (!f) { out("SEEN pvf won't open, %x", (unsigned)e); continue; }
        scePvfSetCharSize(f, 10.125f, 10.125f); ScePvfFontInfo fi{}; int q = scePvfGetFontInfo(f, &fi); const int* m = (const int*)&fi; const float* k = (const float*)&fi + 10;
        out("SEEN pvf font %x: %d %d %d %d  %d %d %d %d  %d %d, %u letters", (unsigned)q, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], fi.numChars); out("SEEN pvf font in ems: %.4f %.4f %.4f %.4f %.4f", k[0], k[1], k[2], k[3], k[8]);
        for (unsigned c : letters) {
            ScePvfCharInfo ci{}; ScePvfIrect box{}; q = scePvfGetCharInfo(f, c, &ci); int q2 = scePvfGetCharImageRect(f, c, &box); m = (const int*)&ci; memset(page, 0, sizeof page);
            ScePvfUserImageBufferRec im{}; im.pixelFormat = SCE_PVF_USERIMAGE_DIRECT8; im.xPos64 = 20 * 64; im.yPos64 = 50 * 64; im.rect = {960, 544}; im.bytesPerLine = 960; im.buffer = page; int q3 = scePvfGetCharGlyphImage(f, c, &im);
            int x0 = 99, y0 = 99, x1 = -1, y1 = -1; for (int b = 0; b < 100; b++) for (int a = 0; a < 100; a++) if (page[b * 960 + a]) { if (a < x0) x0 = a; if (a > x1) x1 = a; if (b < y0) y0 = b; if (b > y1) y1 = b; }
            out("SEEN pvf U+%04X %d %x %x %x: %d %d %d %d %d  %d %d %d %d  %d %d %d %d  %d %d  box %d %d  drawn %d %d %d %d ink %u", c, scePvfIsElement(f, c), (unsigned)q, (unsigned)q2, (unsigned)q3, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13], m[14], box.width, box.height, x0, y0, x1, y1, ink(100, 100)); }
        ScePvfKerningInfo kn{}; q = scePvfGetKerningInfo(f, 'A', 'V', &kn); out("SEEN pvf A then V: %x %d %d %.4f", (unsigned)q, *(int*)&kn, ((int*)&kn)[1], ((float*)&kn)[2]);
        if (lang) { // a line of it on the screen, its pen where it should be to a 64th of a pixel
            const char* t[] = {"", "日本語：ひらがな、カタカナ、漢字", "The quick brown fox jumps over the lazy dog. 0123456789 àéîöü", "한국어: 다람쥐 헌 쳇바퀴에 타고파", "中文：天地玄黄，宇宙洪荒", "CJK: 日本 中国 한국"};
            memset(page, 0, sizeof page); int x = 24 * 64; scePvfSetCharSize(f, 14, 14); for (const char* s = t[lang]; *s;) { unsigned c = next(s); ScePvfCharInfo ci{}; if (scePvfGetCharInfo(f, c, &ci)) continue; ScePvfUserImageBufferRec im{}; im.pixelFormat = SCE_PVF_USERIMAGE_DIRECT8; im.xPos64 = x; im.yPos64 = 50 * 64; im.rect = {960, 544}; im.bytesPerLine = 960; im.buffer = page; scePvfGetCharGlyphImage(f, c, &im); x += ci.glyphMetrics.horizontalAdvance64; }
            check("pvf: a line of text", ink(960, 80) > 1000); for (int b = 0; b < 80; b++) for (int a = 0; a < 960; a++) if (page[b * 960 + a]) fb[(y + b - 20) * 960 + a] = 0xFF000000 | page[b * 960 + a] * 0x10101u; y += 42; }
        scePvfClose(f); }
    auto bad = scePvfOpen(lib, 999, 1, &e); out("SEEN pvf open a font there isn't: %p %x", (void*)bad, (unsigned)e); bad = scePvfOpenUserFile(lib, (ScePvfPointer) "app0:nope.pvf", 1, &e); out("SEEN pvf open a missing file: %p %x", (void*)bad, (unsigned)e);
    check("pvf: close the library", scePvfDoneLib(lib) == 0);
}
static void pgf() {
    SceFontNewLibParams r{}; r.numFonts = 4; r.allocFunc = get; r.freeFunc = give; unsigned e = 0; auto lib = sceFontNewLib(&r, &e); check("pgf: open the library", lib && !e); if (!lib) return;
    int n = sceFontGetNumFontList(lib, &e); out("SEEN pgf fonts %d", n); static SceFontStyle all[64]; if (n > 64) n = 64; sceFontGetFontList(lib, all, n);
    for (int i = 0; i < n; i++) out("SEEN pgf %d: %s, %s, size %g %g at %g %g, weight %g, family %d style %d.%d language %d region %d country %d", i, all[i].fontFileName, all[i].fontName, all[i].fontH, all[i].fontV, all[i].fontHRes, all[i].fontVRes, all[i].fontWeight, all[i].fontFamily, all[i].fontStyle, all[i].fontStyleSub, all[i].fontLanguage, all[i].fontRegion, all[i].fontCountry);
    int y = 290;
    for (int lang = 0; lang <= 4; lang++) {
        SceFontStyle s{}; s.fontLanguage = lang; int i = sceFontFindOptimumFont(lib, &s, &e); out("SEEN pgf best for language %d: %d, error %x", lang, i, e); if (i < 0) continue;
        auto f = sceFontOpen(lib, i, 0, &e); if (!f) { out("SEEN pgf won't open, %x", e); continue; }
        SceFontInfo fi{}; int q = sceFontGetFontInfo(f, &fi); const int* m = (const int*)&fi; const unsigned short* wh = (const unsigned short*)&fi + 40;
        out("SEEN pgf font %x: %d %d %d %d  %d %d %d %d  %d %d, %d by %d, %u letters", (unsigned)q, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], wh[0], wh[1], (unsigned)m[21]);
        for (unsigned c : letters) {
            SceFontCharInfo ci{}; q = sceFontGetCharInfo(f, c, &ci); m = (const int*)&ci; memset(page, 0, sizeof page); SceFontGlyphImage im{}; im.pixelFormat = SCE_FONT_PIXELFORMAT_8; im.xPos64 = 20 * 64; im.yPos64 = 50 * 64; im.bufWidth = 960; im.bufHeight = 544; im.bytesPerLine = 960; im.bufferPtr = (unsigned)page; int q3 = sceFontGetCharGlyphImage(f, c, &im);
            int x0 = 99, y0 = 99, x1 = -1, y1 = -1; for (int b = 0; b < 100; b++) for (int a = 0; a < 100; a++) if (page[b * 960 + a]) { if (a < x0) x0 = a; if (a > x1) x1 = a; if (b < y0) y0 = b; if (b > y1) y1 = b; }
            out("SEEN pgf U+%04X %x %x: %d %d %d %d  %d %d %d %d  %d %d %d %d  %d %d  drawn %d %d %d %d ink %u", c, (unsigned)q, (unsigned)q3, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13], x0, y0, x1, y1, ink(100, 100)); }
        if (lang) {
            const char* t[] = {"", "日本語：ひらがな、カタカナ、漢字", "The older library: the quick brown fox jumps over the lazy dog.", "한국어: 다람쥐 헌 쳇바퀴에 타고파", "中文：天地玄黄，宇宙洪荒"};
            memset(page, 0, sizeof page); int x = 24 * 64; for (const char* s = t[lang]; *s;) { unsigned c = next(s); SceFontCharInfo ci{}; if (sceFontGetCharInfo(f, c, &ci)) continue; SceFontGlyphImage im{}; im.pixelFormat = SCE_FONT_PIXELFORMAT_8; im.xPos64 = ((x >> 6) + (int)ci.bitmapLeft) * 64; im.yPos64 = (50 - (int)ci.bitmapTop) * 64; im.bufWidth = 960; im.bufHeight = 544; im.bytesPerLine = 960; im.bufferPtr = (unsigned)page; sceFontGetCharGlyphImage(f, c, &im); x += ci.sfp26AdvanceH; }
            check("pgf: a line of text", ink(960, 80) > 1000); for (int b = 0; b < 80; b++) for (int a = 0; a < 960; a++) if (page[b * 960 + a]) fb[(y + b - 20) * 960 + a] = 0xFF000000 | page[b * 960 + a] * 0x10101u; y += 36; }
        sceFontClose(f); }
    check("pgf: close the library", sceFontDoneLib(lib) == 0);
}
int main() {
    screen_open(); screen_line("Text test. The top lines are ScePvf's, the lower ones ScePgf's."); sceSysmoduleLoadModule(SCE_SYSMODULE_PGF); pvf(); pgf(); out("%d passed, %d failed", passed, failed);
    sceIoMkdir("ux0:data/vitamink-text", 0777); int f = sceIoOpen("ux0:data/vitamink-text/results.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777); sceIoWrite(f, report.data(), report.size()); sceIoClose(f);
    char b[80]; snprintf(b, sizeof b, "%s: %d passed, %d failed. Saved to", failed ? "FAIL" : "PASS", passed, failed); screen_line(b); screen_line("ux0:data/vitamink-text/results.txt. Start finishes.");
    for (SceCtrlData c{}; !(c.buttons & SCE_CTRL_START);) { sceCtrlReadBufferPositive(0, &c, 1); sceDisplayWaitVblankStart(); }
    sceKernelExitProcess(0);
}
