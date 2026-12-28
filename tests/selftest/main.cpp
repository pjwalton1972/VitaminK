// SPDX-License-Identifier: GPL-3.0-or-later
// Runs on a real Vita and in the emulator, and says the same thing on both.
//   PASS/FAIL  has one right answer
//   SEEN       whatever the system did: compare the two results files
// Results go to ux0:data/vitamink-selftest/results.txt (and the screen).
#include <arm_neon.h>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/rtc.h>
#include "screen.h"

static int passed, failed;
static std::string report;
static void out(const char* f, ...) {
    char b[256]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
    report += b; report += "\n"; screen_line(b); sceClibPrintf("%s\n", b);
}
static void check(const char* name, bool ok) { ok ? passed++ : failed++; out("%s  %s", ok ? "PASS" : "FAIL", name); }
static void seen(const char* name, unsigned v) { out("SEEN  %-44s %08x", name, v); }
#define NOINLINE __attribute__((noinline))

// ---- CPU
static volatile int vi = -7, vj = 3; static volatile unsigned vu = 0x80000001; static volatile float vf = 2.0f; static volatile double vd = 2.0;

static void cpu_integer() {
    unsigned r, q, flags;
    check("division and remainder", vi / vj == -2 && vi % vj == -1 && vu / 7u == 306783378u);
    check("64-bit multiply", (long long)vi * 1000000007LL == -7000000049LL);
    asm("umull %0, %1, %2, %2" : "=&r"(r), "=&r"(q) : "r"(vu)); check("umull", r == 1 && q == 0x40000001);
    asm("clz %0, %1" : "=r"(r) : "r"(0x00010000)); check("clz", r == 15);
    asm("rbit %0, %1" : "=r"(r) : "r"(vu)); check("rbit", r == 0x80000001);
    asm("rev %0, %1" : "=r"(r) : "r"(0x11223344)); check("rev", r == 0x44332211);
    asm("ubfx %0, %1, #8, #12" : "=r"(r) : "r"(0x00ABCD00)); check("ubfx", r == 0xBCD);
    asm("sbfx %0, %1, #8, #8" : "=r"(r) : "r"(0x0000F000)); check("sbfx", r == 0xFFFFFFF0);
    r = 0xFFFFFFFF; asm("bfi %0, %1, #4, #8" : "+r"(r) : "r"(0)); check("bfi", r == 0xFFFFF00F);
    asm("ssat %0, #8, %1" : "=r"(r) : "r"(1000)); check("ssat", r == 127);
    asm("usat %0, #8, %1" : "=r"(r) : "r"(-5)); check("usat", r == 0);
    asm("qadd %0, %1, %2" : "=r"(r) : "r"(0x7FFFFFFF), "r"(1)); check("qadd", r == 0x7FFFFFFF);
    asm("uadd8 %0, %1, %2" : "=r"(r) : "r"(0xFF010203), "r"(0x02010101)); check("uadd8", r == 0x01020304);
    asm("smlad %0, %1, %2, %3" : "=r"(r) : "r"(0x00020003), "r"(0x00040005), "r"(1)); check("smlad", r == 24);
    asm("adds %0, %2, %2\n mrs %1, apsr" : "=&r"(r), "=&r"(flags) : "r"(0x80000000) : "cc"); check("flags after an add (Z, C, V)", (flags >> 28) == 7);
    asm("movs %0, %2, lsl #1\n mrs %1, apsr" : "=&r"(r), "=&r"(flags) : "r"(vu) : "cc"); check("shifter carry", r == 2 && (flags >> 29 & 1));
}
static void cpu_float() {
    check("float sqrt, bit exact", [] { float f = std::sqrt(vf); unsigned u; memcpy(&u, &f, 4); return u == 0x3FB504F3; }());
    check("double divide, bit exact", [] { double d = 1.0 / (vd + 1); unsigned long long u; memcpy(&u, &d, 8); return u == 0x3FD5555555555555ull; }());
    volatile float big = 3e9f, neg = -1.5f, nan = NAN; int i; unsigned u;
    asm("vcvt.s32.f32 s0, %1\n vmov %0, s0" : "=r"(i) : "t"((float)big) : "s0"); check("float to int saturates", i == 0x7FFFFFFF);
    asm("vcvt.u32.f32 s0, %1\n vmov %0, s0" : "=r"(u) : "t"((float)neg) : "s0"); check("negative to unsigned is 0", u == 0);
    asm("vcvt.s32.f32 s0, %1\n vmov %0, s0" : "=r"(i) : "t"((float)nan) : "s0"); check("NaN to int is 0", i == 0);
    check("NaN compares unordered", !(nan < 1.f) && !(nan > 1.f) && nan != nan);
    check("maths library", std::fabs(std::sin(vd) - 0.90929742682568171) < 1e-15 && std::fabs(std::pow(vd, 0.5) - 1.4142135623730951) < 1e-15);
    asm("vmrs %0, fpscr" : "=r"(u)); seen("FPSCR in the main thread", u & 0x07FFFFFF);
}
static void cpu_neon() {
    const float a[4] = {1, 2, 3, 4}, b[4] = {10, 20, 30, 40}; float r[4];
    vst1q_f32(r, vmlaq_f32(vld1q_f32(b), vld1q_f32(a), vld1q_f32(a))); check("NEON vmla", r[0] == 11 && r[1] == 24 && r[2] == 39 && r[3] == 56);
    uint8_t s[24], d[8]; for (int i = 0; i < 24; i++) s[i] = i;
    uint8x8x3_t t = vld3_u8(s); vst1_u8(d, t.val[1]); check("NEON vld3", d[0] == 1 && d[7] == 22);
    uint8_t idx[8] = {7, 0, 9, 3, 255, 1, 2, 4}; vst1_u8(d, vtbl1_u8(vld1_u8(s), vld1_u8(idx))); check("NEON vtbl", d[0] == 7 && d[2] == 0 && d[4] == 0 && d[7] == 4);
    int16_t x[4] = {30000, -30000, 100, -100}, y[4]; vst1_s16(y, vqadd_s16(vld1_s16(x), vld1_s16(x))); check("NEON vqadd", y[0] == 32767 && y[1] == -32768 && y[2] == 200);
    uint32_t e; float32x4_t re = vrecpeq_f32(vdupq_n_f32(vf + 1)); memcpy(&e, &re, 4); check("NEON vrecpe, exact estimate", e == 0x3EAA8000);
    re = vrsqrteq_f32(vdupq_n_f32(vf)); memcpy(&e, &re, 4); check("NEON vrsqrte, exact estimate", e == 0x3F348000);
}
static void cpp_runtime() {
    int caught = 0; struct Guard { int& n; ~Guard() { n += 10; } };
    try { Guard g{caught}; throw std::runtime_error("x"); } catch (const std::exception& e) { caught += e.what()[0] == 'x'; }
    check("C++ exceptions and unwinding", caught == 11);
    std::map<int, std::string> m; for (int i = 0; i < 2000; i++) m[(i * 7919) % 2003] = std::to_string(i);
    check("C++ containers", m.size() == 2000 && m[7919 % 2003] == "1");
}

// ---- Threads
static int adder(SceSize n, void* p) { int* a = (int*)p; return n == 8 ? a[0] + a[1] : -1; }
static SceUID spawn(SceKernelThreadEntry f, SceSize n = 0, void* p = nullptr, int prio = 0x10000100) {
    SceUID t = sceKernelCreateThread("test", f, prio, 0x10000, 0, 0, nullptr); sceKernelStartThread(t, n, p); return t;
}
static int join(SceUID t) { int s = -99; sceKernelWaitThreadEnd(t, &s, nullptr); sceKernelDeleteThread(t); return s; }

static SceUID mtx, sem, flag, cond, cmtx; static SceKernelLwMutexWork lw; static int shared, ready_count; static std::atomic<int> atom;
static int hammer(SceSize, void*) {
    for (int i = 0; i < 2000; i++) { sceKernelLockMutex(mtx, 1, nullptr); int v = shared; if (i % 100 == 0) sceKernelDelayThread(10); shared = v + 1; sceKernelUnlockMutex(mtx, 1); atom++; }
    return 0;
}
static int hammer_lw(SceSize, void*) {
    for (int i = 0; i < 2000; i++) { sceKernelLockLwMutex(&lw, 1, nullptr); int v = shared; if (i % 100 == 0) sceKernelDelayThread(10); shared = v + 1; sceKernelUnlockLwMutex(&lw, 1); }
    return 0;
}
static int ponger(SceSize, void*) { for (int i = 0; i < 100; i++) { sceKernelWaitSema(sem, 1, nullptr); shared++; sceKernelSetEventFlag(flag, 1); } return 0; }
static int cond_waiter(SceSize, void*) {
    sceKernelLockMutex(cmtx, 1, nullptr); ready_count++;
    while (!shared) sceKernelWaitCond(cond, nullptr);
    ready_count--; sceKernelUnlockMutex(cmtx, 1); return 7;
}
static int spinner(SceSize, void*) { while (!atom.load()) {} return 5; }

static void threads() {
    int a[2] = {40, 2}; check("a thread gets its arguments, returns a result", join(spawn(adder, sizeof a, a)) == 42);
    mtx = sceKernelCreateMutex("m", 0, 0, nullptr); shared = 0; atom = 0;
    SceUID t[4]; for (auto& x : t) x = spawn(hammer); for (auto x : t) join(x);
    check("4 threads share a mutex", shared == 8000); check("4 threads share an atomic", atom == 8000);
    sceKernelCreateLwMutex(&lw, "l", 0, 0, nullptr); shared = 0;
    for (auto& x : t) x = spawn(hammer_lw); for (auto x : t) join(x);
    check("4 threads share a light mutex", shared == 8000);
    sem = sceKernelCreateSema("s", 0, 0, 10, nullptr); flag = sceKernelCreateEventFlag("f", 0, 0, nullptr); shared = 0;
    SceUID p = spawn(ponger); bool ok = true;
    for (int i = 0; i < 100; i++) { sceKernelSignalSema(sem, 1); unsigned b; ok &= sceKernelWaitEventFlag(flag, 1, 1 | 2, &b, nullptr) == 0 && shared == i + 1; }
    join(p); check("semaphore and event flag ping-pong", ok);
    cond = sceKernelCreateCond("c", 0, cmtx = sceKernelCreateMutex("cm", 0, 0, nullptr), nullptr); shared = 0;
    for (auto& x : t) x = spawn(cond_waiter);
    while (true) { sceKernelLockMutex(cmtx, 1, nullptr); int n = ready_count; sceKernelUnlockMutex(cmtx, 1); if (n == 4) break; sceKernelDelayThread(1000); }
    sceKernelLockMutex(cmtx, 1, nullptr); shared = 1; sceKernelSignalCondAll(cond); sceKernelUnlockMutex(cmtx, 1);
    ok = true; for (auto x : t) ok &= join(x) == 7; check("condition variable wakes everyone", ok && ready_count == 0);
    atom = 0; p = spawn(spinner, 0, nullptr, 0x10000100 - 10); sceKernelDelayThread(20000); atom = 1; check("a spinning thread doesn't stop the others", join(p) == 5);
    SceUInt64 s = sceKernelGetProcessTimeWide(); sceKernelDelayThread(50000); SceUInt64 d = sceKernelGetProcessTimeWide() - s; check("delay lasts as long as asked", d >= 50000 && d < 70000);
    s = sceKernelGetProcessTimeWide(); for (int i = 0; i < 60; i++) sceDisplayWaitVblankStart(); d = sceKernelGetProcessTimeWide() - s; check("60 vblanks take about a second", d > 975000 && d < 1025000);
}
static int hold(SceSize, void*) { sceKernelLockMutex(mtx, 1, nullptr); sceKernelSignalSema(sem, 1); sceKernelDelayThread(100000); sceKernelUnlockMutex(mtx, 1); return 0; }
static int grab_and_go(SceSize, void*) { sceKernelLockMutex(mtx, 1, nullptr); return 0; }

static void kernel_answers() { // what does the system say when things go wrong?
    seen("wait on a bad semaphore", sceKernelWaitSema(0x12345, 1, nullptr)); seen("poll an empty semaphore", sceKernelPollSema(sem, 1));
    seen("semaphore over its limit", sceKernelSignalSema(sem, 11)); seen("semaphore signal of 0", sceKernelSignalSema(sem, 0));
    unsigned to = 5000; seen("semaphore timeout", sceKernelWaitSema(sem, 1, &to)); seen("  time left", to);
    seen("unlock a free mutex", sceKernelUnlockMutex(mtx, 1)); sceKernelLockMutex(mtx, 1, nullptr);
    seen("lock a plain mutex twice", sceKernelLockMutex(mtx, 1, nullptr)); seen("unlock it by 2", sceKernelUnlockMutex(mtx, 2)); sceKernelUnlockMutex(mtx, 1);
    SceUID t = spawn(hold); sceKernelWaitSema(sem, 1, nullptr); seen("try a held mutex", sceKernelTryLockMutex(mtx, 1));
    to = 5000; seen("mutex timeout", sceKernelLockMutex(mtx, 1, &to)); seen("  time left", to); join(t);
    seen("lock a mutex by 0", sceKernelLockMutex(mtx, 0, nullptr)); seen("bad mutex", sceKernelLockMutex(0x12345, 1, nullptr));
    seen("unlock a free light mutex", sceKernelUnlockLwMutex(&lw, 1)); sceKernelLockLwMutex(&lw, 1, nullptr); seen("lock a light mutex twice", sceKernelLockLwMutex(&lw, 1, nullptr)); sceKernelUnlockLwMutex(&lw, 1);
    join(spawn(grab_and_go)); to = 5000; seen("mutex whose owner has ended", sceKernelLockMutex(mtx, 1, &to)); sceKernelUnlockMutex(mtx, 1);
    seen("poll an unset flag", sceKernelPollEventFlag(flag, 4, 0, nullptr)); to = 5000; seen("flag timeout", sceKernelWaitEventFlag(flag, 4, 0, nullptr, &to));
    sceKernelLockMutex(cmtx, 1, nullptr); to = 5000; seen("condition timeout", sceKernelWaitCond(cond, &to)); sceKernelUnlockMutex(cmtx, 1); seen("condition without its mutex", sceKernelWaitCond(cond, nullptr));
    seen("start a bad thread", sceKernelStartThread(0x12345, 0, nullptr)); seen("tiny stack", sceKernelCreateThread("t", adder, 0x10000100, 0x100, 0, 0, nullptr));
    seen("odd block size", sceKernelAllocMemBlock("b", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, 0x1001, nullptr)); seen("free a bad block", sceKernelFreeMemBlock(0x12345));
    SceKernelThreadInfo i; memset(&i, 0, sizeof i); i.size = sizeof i; sceKernelGetThreadInfo(sceKernelGetThreadId(), &i);
    seen("main thread priority", i.currentPriority); seen("main thread stack size", i.stackSize); seen("main thread attributes", i.attr); seen("main thread affinity", i.currentCpuAffinityMask); seen("main thread status", i.status);
}
static void files() {
    const char* f = "ux0:data/vitamink-selftest/scratch.bin"; char b[64] = {}; SceIoStat st;
    int fd = sceIoOpen(f, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777); bool ok = fd >= 0 && sceIoWrite(fd, "hello vita", 10) == 10 && sceIoClose(fd) >= 0; check("write a file", ok);
    fd = sceIoOpen(f, SCE_O_RDONLY, 0); ok = sceIoLseek(fd, -4, SCE_SEEK_END) == 6 && sceIoRead(fd, b, 64) == 4 && !memcmp(b, "vita", 4); check("seek and read it back", ok);
    seen("write to a read-only file", sceIoWrite(fd, "x", 1)); sceIoClose(fd);
    check("its size", sceIoGetstat(f, &st) >= 0 && st.st_size == 10); seen("its mode", st.st_mode); seen("its attributes", st.st_attr);
    fd = sceIoOpen(f, SCE_O_WRONLY | SCE_O_APPEND, 0777); sceIoWrite(fd, "!", 1); sceIoClose(fd); check("append", sceIoGetstat(f, &st) >= 0 && st.st_size == 11);
    int d = sceIoDopen("ux0:data/vitamink-selftest"), n = 0; SceIoDirent e; memset(&e, 0, sizeof e); while (sceIoDread(d, &e) > 0) n += !strcmp(e.d_name, "scratch.bin"); sceIoDclose(d); check("find it in its folder", n == 1);
    check("delete it", sceIoRemove(f) >= 0 && sceIoGetstat(f, &st) < 0);
    seen("open a missing file", sceIoOpen(f, SCE_O_RDONLY, 0)); seen("open a missing folder", sceIoDopen("ux0:data/nope")); seen("make a folder that exists", sceIoMkdir("ux0:data/vitamink-selftest", 0777));
    seen("read a bad handle", sceIoRead(0x12345, b, 1)); seen("an unknown device", sceIoOpen("nope0:x", SCE_O_RDONLY, 0)); seen("write to app0", sceIoOpen("app0:x", SCE_O_WRONLY | SCE_O_CREAT, 0777));
    FILE* c = fopen("app0:sce_sys/param.sfo", "rb"); check("C library reads the package", c && fread(b, 1, 4, c) == 4 && !memcmp(b, "\0PSF", 4)); if (c) fclose(c);
}
static void clock_tests() {
    SceDateTime d = {2024, 2, 29, 23, 59, 59, 999999}; SceRtcTick t, u; sceRtcGetTick(&d, &t); check("date to tick", t.tick == 63844847999999999ull);
    sceRtcTickAddMicroseconds(&u, &t, 1); sceRtcSetTick(&d, &u); check("a leap day rolls over", d.year == 2024 && d.month == 3 && d.day == 1 && d.hour == 0);
    d = {2024, 1, 31, 0, 0, 0, 0}; sceRtcGetTick(&d, &t); sceRtcTickAddMonths(&u, &t, 1); sceRtcSetTick(&d, &u); check("31 January plus a month", d.month == 2 && d.day == 29);
    check("day of the week", sceRtcGetDayOfWeek(2026, 12, 28) == 1); d = {2023, 2, 29, 0, 0, 0, 0}; seen("29 February 2023", sceRtcCheckValid(&d));
}

int main() {
    screen_open();
    sceIoMkdir("ux0:data", 0777); sceIoMkdir("ux0:data/vitamink-selftest", 0777);
    out("VitaminK self-test 1");
    cpu_integer(); cpu_float(); cpu_neon(); cpp_runtime(); threads(); kernel_answers(); files(); clock_tests();
    out("%d passed, %d failed", passed, failed);
    int fd = sceIoOpen("ux0:data/vitamink-selftest/results.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd >= 0) { sceIoWrite(fd, report.data(), report.size()); sceIoClose(fd); }
    screen_line("Saved in ux0:data/vitamink-selftest/results.txt"); screen_line("Press X to leave.");
    for (int i = 0; i < 60 * 60; i++) { SceCtrlData c; sceCtrlPeekBufferPositive(0, &c, 1); if (c.buttons & SCE_CTRL_CROSS) break; sceDisplayWaitVblankStart(); }
    return failed != 0;
}
