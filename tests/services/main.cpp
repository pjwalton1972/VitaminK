// SPDX-License-Identifier: GPL-3.0-or-later
// Tries small services that games use: extra content, safe memory, settings, and libraries loaded as it goes. Each line is
// a question and its answer. Run by tests/services/run.sh, which puts the files that it asks for in place.
#include <cstdio>
#include <cstring>
#include <psp2/apputil.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/system_param.h>
#include <psp2/motion.h>
#include <psp2/touch.h>
#include <psp2/libime.h>
#include <psp2/rtc.h>
#include <psp2/kernel/libkernel.h>

extern "C" { int sceSasGetNeededMemorySize(const char*, size_t*); int sceSasInit(const char*, void*, size_t); int sceSasExit(void**, size_t*); int sceSasCore(short*); int sceSasSetVoice(int, const void*, size_t, int); int sceSasSetPitch(int, int);
int sceSasSetVolume(int, int, int, int, int); int sceSasSetSimpleADSR(int, int, int); int sceSasSetKeyOn(int); int sceSasGetEnvelope(int); int sceSasGetEndState(int); SceUID sceKernelCreateSimpleEvent(const char*, SceUInt32, SceUInt32, const void*); int sceKernelSetEvent(SceUID, SceUInt32, SceUInt64); int sceKernelClearEvent(SceUID, SceUInt32); }
extern "C" { unsigned int _newlib_heap_size_user = 4 << 20; int sceAppUtilDrmOpen(const char* name, const void* mount); int sceAppUtilDrmClose(const char* name, const void* mount); }

static SceWChar16 typed[33]; static int closed; alignas(16) static char room[SCE_IME_WORK_BUFFER_SIZE];
static void keyboard(void* arg, const SceImeEventData* e) { // the keyboard within the program's picture
    if (e->id == SCE_IME_EVENT_OPEN) printf("keyboard open %d, %u by %u at %u\n", arg == &closed, unsigned(e->param.rect.width), unsigned(e->param.rect.height), unsigned(e->param.rect.y));
    if (e->id == SCE_IME_EVENT_UPDATE_TEXT) { char s[33]{}; for (int i = 0; i < 32 && e->param.text.str[i]; i++) s[i] = char(e->param.text.str[i]); printf("typed %s, caret %u\n", s, unsigned(e->param.text.caretIndex)); }
    if (e->id == SCE_IME_EVENT_PRESS_ENTER) printf("enter\n");
    if (e->id == SCE_IME_EVENT_PRESS_CLOSE) { printf("closed\n"); closed = 1; }
}

int main() {
    SceAppUtilInitParam ip{}; SceAppUtilBootParam bp{}; sceAppUtilInit(&ip, &bp);
    int v = -1; sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &v); printf("language %d\n", v); sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &v); printf("enter %d\n", v);
    SceChar8 name[32]{}; int r = sceAppUtilSystemParamGetString(SCE_SYSTEM_PARAM_ID_USERNAME, name, 32); printf("name %d %d\n", r, int(strlen(reinterpret_cast<char*>(name)) > 0));

    char id[20] = "TESTCONTENT00001"; printf("extra content %d\n", sceAppUtilDrmOpen(id, nullptr)); char other[20] = "TESTCONTENT00002"; printf("content that isn't there %d\n", sceAppUtilDrmOpen(other, nullptr) < 0);
    if (int d = sceIoDopen("addcont0:"); d >= 0) { SceIoDirent e{}; while (sceIoDread(d, &e) > 0) printf("in it: %s\n", e.d_name); sceIoDclose(d); } else printf("couldn't list it\n");
    char text[16]{}; if (int f = sceIoOpen("addcont0:TESTCONTENT00001/hello.txt", SCE_O_RDONLY, 0); f >= 0) { sceIoRead(f, text, 15); sceIoClose(f); } printf("it says %s\n", text);

    char out[32] = "kept apart", in[32]{}; int w = sceAppUtilSaveSafeMemory(out, 32, 0x100), g = sceAppUtilLoadSafeMemory(in, 32, 0x100); printf("safe memory %d %d %s\n", w, g, in); printf("too far %d\n", sceAppUtilSaveSafeMemory(out, 32, 0xFFF0) < 0);

    int told = 0, *where = &told, status = -1; SceUID m = sceKernelLoadStartModule("app0:library.suprx", 4, &where, 0, nullptr, &status); printf("library %d status %d told %d\n", m > 0, status, told);
    where = &told; int un = sceKernelStopUnloadModule(m, 4, &where, 0, nullptr, &status); printf("unloaded %d told %d\n", un, told); m = sceKernelLoadStartModule("app0:library.suprx", 4, &where, 0, nullptr, &status); printf("and again %d told %d\n", m > 0, told);
    printf("no such library %d\n", sceKernelLoadStartModule("app0:nothing.suprx", 0, nullptr, 0, nullptr, nullptr) < 0);
    SceTouchSamplingState s; sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START); sceTouchGetSamplingState(SCE_TOUCH_PORT_BACK, &s); printf("touch %d\n", int(s));
    auto held = [](const char* how) { // which way it's held: run.sh tilts it at 1 second (upright, facing us) and at 3 (on its left side)
        SceMotionState m; if (sceMotionGetState(&m)) { printf("no state\n"); return; } auto& r = m.rotationMatrix; auto n = [](float v) { return v == 0 ? 0.f : v; }; auto r1 = [n](float v) { return n(int(v * 10 + (v < 0 ? -.5f : .5f)) / 10.f); };
        printf("%s: down %g %g %g, turn %g %g %g %g, right %g %g %g, up %g %g %g, side %g %g %g\n", how, r1(m.acceleration.x), r1(m.acceleration.y), r1(m.acceleration.z), r1(m.deviceQuat.x), r1(m.deviceQuat.y), r1(m.deviceQuat.z), r1(m.deviceQuat.w), r1(r.x.x), r1(r.x.y), r1(r.x.z), r1(r.y.x), r1(r.y.y), r1(r.y.z), r1(m.basicOrientation.x), r1(m.basicOrientation.y), r1(m.basicOrientation.z)); };
    sceMotionStartSampling(); held("flat"); while (sceKernelGetProcessTimeWide() < 3000000) { SceMotionState m; sceMotionGetState(&m); sceKernelDelayThread(16000); } held("upright"); while (sceKernelGetProcessTimeWide() < 5500000) { SceMotionState m; sceMotionGetState(&m); sceKernelDelayThread(16000); } held("on its left side");
    SceImeParam k; sceImeParamInit(&k); k.work = room; k.arg = &closed; k.handler = keyboard; k.maxTextLength = 32; k.inputTextBuffer = typed; printf("before it's open %x\n", sceImeUpdate());
    printf("open %d\n", sceImeOpen(&k)); for (int i = 0; i < 100 && !closed; i++) { sceImeUpdate(); sceKernelDelayThread(16000); } printf("close %d\n", sceImeClose());
    SceDateTime d{}; d.year = 2027; d.month = 1; d.day = 1; SceUInt64 t = 0; sceRtcGetWin32FileTime(&d, &t); printf("windows time %llu\n", static_cast<unsigned long long>(t));
    // Simple events
    SceUID ev = sceKernelCreateSimpleEvent("event", 0, 0, nullptr); SceUInt32 got = 0, limit = 1000; SceUInt64 mine = 0; printf("nothing yet %d\n", sceKernelWaitEvent(ev, 6, &got, &mine, &limit) < 0);
    sceKernelSetEvent(ev, 4, 0x123456789ull); int ew = sceKernelWaitEvent(ev, 6, &got, &mine, nullptr); printf("event %d %x %llx\n", ew, unsigned(got), static_cast<unsigned long long>(mine)); sceKernelClearEvent(ev, ~4u); limit = 1000; printf("cleared %d\n", sceKernelWaitEvent(ev, 6, &got, &mine, &limit) < 0);
    // The synthesiser: a steady sound (every sample 0x1000), its envelope, and its ending
    size_t need = 0; printf("sas %d %d\n", sceSasGetNeededMemorySize("", &need), need > 0); alignas(16) static char synth[0x20000]; alignas(16) static unsigned char vag[16 * 20]; alignas(16) static short heard[512];
    for (int b = 0; b < 20; b++) { vag[b * 16] = 0; vag[b * 16 + 1] = b == 19 ? 1 : 0; for (int i = 2; i < 16; i++) vag[b * 16 + i] = 0x11; }
    printf("init %d\n", sceSasInit("", synth, need)); sceSasSetVoice(3, vag, sizeof vag, 0); sceSasSetPitch(3, 0x1000); sceSasSetVolume(3, 0x1000, 0x800, 0, 0); sceSasSetSimpleADSR(3, 0x000F, 0x0000); sceSasSetKeyOn(3);
    sceSasCore(heard); printf("heard %d %d, envelope %x\n", heard[510], heard[511], sceSasGetEnvelope(3)); sceSasCore(heard); sceSasCore(heard); printf("over %d, silent %d\n", sceSasGetEndState(3), heard[511] == 0); printf("exit %d\n", sceSasExit(nullptr, nullptr));
    fflush(stdout); sceKernelExitProcess(0); return 0;
}
