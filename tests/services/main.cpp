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
#include <psp2/touch.h>

extern "C" { unsigned int _newlib_heap_size_user = 4 << 20; int sceAppUtilDrmOpen(const char* name, const void* mount); int sceAppUtilDrmClose(const char* name, const void* mount); }

int main() {
    SceAppUtilInitParam ip{}; SceAppUtilBootParam bp{}; sceAppUtilInit(&ip, &bp);
    int v = -1; sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &v); printf("language %d\n", v); sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &v); printf("enter %d\n", v);
    SceChar8 name[32]{}; int r = sceAppUtilSystemParamGetString(SCE_SYSTEM_PARAM_ID_USERNAME, name, 32); printf("name %d %d\n", r, int(strlen(reinterpret_cast<char*>(name)) > 0));

    char id[20] = "TESTCONTENT00001"; printf("extra content %d\n", sceAppUtilDrmOpen(id, nullptr)); char other[20] = "TESTCONTENT00002"; printf("content that isn't there %d\n", sceAppUtilDrmOpen(other, nullptr) < 0);
    if (int d = sceIoDopen("addcont0:"); d >= 0) { SceIoDirent e{}; while (sceIoDread(d, &e) > 0) printf("in it: %s\n", e.d_name); sceIoDclose(d); } else printf("couldn't list it\n");
    char text[16]{}; if (int f = sceIoOpen("addcont0:TESTCONTENT00001/hello.txt", SCE_O_RDONLY, 0); f >= 0) { sceIoRead(f, text, 15); sceIoClose(f); } printf("it says %s\n", text);

    char out[32] = "kept apart", in[32]{}; int w = sceAppUtilSaveSafeMemory(out, 32, 0x100), g = sceAppUtilLoadSafeMemory(in, 32, 0x100); printf("safe memory %d %d %s\n", w, g, in); printf("too far %d\n", sceAppUtilSaveSafeMemory(out, 32, 0xFFF0) < 0);

    int told = 0, *where = &told, status = -1; SceUID m = sceKernelLoadStartModule("app0:library.suprx", 4, &where, 0, nullptr, &status); printf("library %d status %d told %d\n", m > 0, status, told);
    printf("no such library %d\n", sceKernelLoadStartModule("app0:nothing.suprx", 0, nullptr, 0, nullptr, nullptr) < 0);
    SceTouchSamplingState s; sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START); sceTouchGetSamplingState(SCE_TOUCH_PORT_BACK, &s); printf("touch %d\n", int(s));
    fflush(stdout); sceKernelExitProcess(0); return 0;
}
