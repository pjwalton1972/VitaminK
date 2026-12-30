// SPDX-License-Identifier: GPL-3.0-or-later
// Plays a short film of our own through SceAvPlayer, and checks what comes out. Each picture has red, green and blue
// quarters, and a grey one that says which picture it is; the sound is 440 Hz on the left and 880 Hz on the right.
// Results go to ux0:data/vitamink-film/results.txt (and the screen). Cross ends it.
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <malloc.h>
#include <vector>
#include <psp2/avplayer.h>
#include <psp2/ctrl.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/sysmodule.h>
#include "screen.h"
extern "C" int sceAvPlayerStreamCount(SceAvPlayerHandle), sceAvPlayerEnableStream(SceAvPlayerHandle, uint32_t); // (in the library, but not in its header)
static SceUID out; static int good, bad;
static void line(const char* f, ...) { char s[160]; va_list a; va_start(a, f); vsnprintf(s, sizeof s, f, a); va_end(a); screen_line(s); printf("%s\n", s); if (out >= 0) { sceIoWrite(out, s, strlen(s)); sceIoWrite(out, "\n", 1); } }
static void check(const char* what, bool ok, const char* f = "", ...) { char s[100]; va_list a; va_start(a, f); vsnprintf(s, sizeof s, f, a); va_end(a); line("%s  %s %s", ok ? "PASS" : "FAIL", what, s); (ok ? good : bad)++; }
static void* get(void*, uint32_t align, uint32_t n) { return memalign(align < 16 ? 16 : align, n); }
static void give_back(void*, void* p) { free(p); }
// Pictures have to be where the graphics processor can see them
static struct { SceUID id; void* p; } blocks[16];
static void* get_picture(void*, uint32_t align, uint32_t n) {
    SceKernelAllocMemBlockOpt o = {}; o.size = sizeof o; o.attr = SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT; o.alignment = align > 0x40000 ? align : 0x40000; n = (n + 0x3FFFF) & ~0x3FFFFu;
    for (auto& b : blocks) if (!b.p) { b.id = sceKernelAllocMemBlock("picture", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, n, &o); if (b.id < 0) return nullptr; sceKernelGetMemBlockBase(b.id, &b.p); sceGxmMapMemory(b.p, n, SCE_GXM_MEMORY_ATTRIB_RW); return b.p; }
    return nullptr;
}
static void give_back_picture(void*, void* p) { for (auto& b : blocks) if (b.p == p) { sceGxmUnmapMemory(p); sceKernelFreeMemBlock(b.id); b = {}; } }
static volatile int events[8], event_n; static SceAvPlayerHandle player; static int pictures_i = -1, sound_i = -1; static SceAvPlayerStreamInfo info[4]; static int streams;
static void happened(void*, int32_t what, int32_t, void*) {
    if (event_n < 8) events[event_n++] = what;
    if (what != 2) return;
    streams = sceAvPlayerStreamCount(player);
    for (int i = 0; i < streams && i < 4; i++) { sceAvPlayerGetStreamInfo(player, i, &info[i]); if (info[i].type == SCE_AVPLAYER_VIDEO) pictures_i = i; if (info[i].type == SCE_AVPLAYER_AUDIO) sound_i = i; if (info[i].type < 2) sceAvPlayerEnableStream(player, i); }
    sceAvPlayerStart(player);
}
int main() {
    setvbuf(stdout, nullptr, _IONBF, 0); screen_open(); sceIoMkdir("ux0:data/vitamink-film", 0777); out = sceIoOpen("ux0:data/vitamink-film/results.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    line("VitaminK film test 1"); check("the player loads", sceSysmoduleLoadModule(SCE_SYSMODULE_AVPLAYER) >= 0);
    SceGxmInitializeParams g = {}; g.displayQueueMaxPendingCount = 2; g.displayQueueCallback = [](const void*) {}; g.displayQueueCallbackDataSize = 4; g.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE; sceGxmInitialize(&g);
    SceAvPlayerInitData d = {}; d.memoryReplacement = {nullptr, get, give_back, get_picture, give_back_picture}; d.eventReplacement.eventCallback = happened; d.basePriority = 0xA0; d.numOutputVideoFrameBuffers = 2;
    player = sceAvPlayerInit(&d); check("a film can be opened", player > 0 && sceAvPlayerAddSource(player, "app0:film.mp4") >= 0); check("it's active while it gets ready", sceAvPlayerIsActive(player));
    int pictures = 0, colours = 0, right = 0, in_order = 0, sounds = 0, rate = 0, channels = 0; long long last = -1, samples = 0, cross[2] = {}; short was[2] = {}; double loud[2] = {}; const uint64_t start = sceKernelGetProcessTimeWide(); uint64_t first = 0, end = 0;
    while (sceAvPlayerIsActive(player) && sceKernelGetProcessTimeWide() - start < 40000000) {
        SceAvPlayerFrameInfo f = {}; bool any = false;
        if (sceAvPlayerGetVideoData(player, &f)) {
            any = true; if (!first) first = sceKernelGetProcessTimeWide();
            pictures++; const int w = f.details.video.width, h = f.details.video.height; const unsigned char *y = f.pData, *uv = y + w * h; in_order += (long long)f.timeStamp > last; last = f.timeStamp;
            auto near = [](int a, int b) { return abs(a - b) <= 6; }; bool ok = w == 480 && h == 272; const int want[3][3] = {{82, 90, 240}, {145, 54, 34}, {41, 240, 110}};
            for (int k = 0; k < 3; k++) { int x = w / 4 + (k == 1) * w / 2, r = h / 4 + (k == 2) * h / 2; ok = ok && near(y[r * w + x], want[k][0]) && near(uv[r / 2 * w + (x & ~1)], want[k][1]) && near(uv[r / 2 * w + (x & ~1) + 1], want[k][2]); }
            colours += ok; const double n = (y[h * 3 / 4 * w + w * 3 / 4] - 20) * 119. / 201; right += fabs(n - f.timeStamp * .03) < 2.5;
        }
        if (sceAvPlayerGetAudioData(player, &f)) {
            any = true; sounds++; rate = f.details.audio.sampleRate; channels = f.details.audio.channelCount; const short* s = (const short*)f.pData; const int n = f.details.audio.size / 2 / (channels ? channels : 1);
            for (int i = 0; i < n; i++, samples++) for (int c = 0; c < 2 && c < channels; c++) { short v = s[i * channels + c]; cross[c] += was[c] < 0 && v >= 0; was[c] = v; loud[c] += double(v) * v; }
        }
        if (!any) sceKernelDelayThread(2000);
    }
    end = sceKernelGetProcessTimeWide(); sceKernelDelayThread(100000);
    check("two streams", streams == 2 && pictures_i >= 0 && sound_i >= 0, "(%d)", streams);
    if (pictures_i >= 0) check("the pictures' size", info[pictures_i].details.video.width == 480 && info[pictures_i].details.video.height == 272, "(%u x %u)", (unsigned)info[pictures_i].details.video.width, (unsigned)info[pictures_i].details.video.height);
    if (pictures_i >= 0) check("how long it is", llabs((long long)info[pictures_i].duration - 4000) < 60, "(%u ms)", (unsigned)info[pictures_i].duration);
    check("pictures came", pictures > 20, "(%d of 120)", pictures); check("in order", in_order == pictures); check("with the right colours", pictures && colours == pictures, "(%d)", colours); check("at the right times", pictures && right == pictures, "(%d)", right);
    check("sound came", sounds > 100 && rate == 48000 && channels == 2, "(%d pieces at %d Hz, %d channels)", sounds, rate, channels); check("all of it", llabs(samples - 192000) < 5000, "(%d samples)", (int)samples);
    if (samples) for (int c = 0; c < 2; c++) { double hz = cross[c] * 48000. / samples; check(c ? "880 Hz on the right" : "440 Hz on the left", fabs(hz - 440 * (c + 1)) < 8, "(%.1f, loudness %d)", hz, (int)sqrt(loud[c] / samples)); }
    check("it's told: ready, playing, stopped", event_n == 3 && events[0] == 2 && events[1] == 3 && events[2] == 1, "(%d %d %d)", events[0], events[1], events[2]);
    line("SEEN  %.2f seconds from the first picture to the end", (end - first) / 1e6); check("closing it", sceAvPlayerClose(player) >= 0);
    line("%d passed, %d failed", good, bad); if (out >= 0) sceIoClose(out);
    for (;;) { SceCtrlData c; sceCtrlPeekBufferPositive(0, &c, 1); if (c.buttons & SCE_CTRL_CROSS) break; sceKernelDelayThread(20000); }
    sceKernelExitProcess(0); return 0;
}
