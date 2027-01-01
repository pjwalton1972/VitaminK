// SPDX-License-Identifier: GPL-3.0-or-later
// A library for tests/services to load while it's running.
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/threadmgr.h>
int _start(SceSize size, const void* args) __attribute__((weak, alias("module_start")));
int module_start(SceSize size, const void* args) {
    int* p = size == 4 ? *(int**)args : 0;
    sceKernelDelayThread(20000); // so that whoever's loading it has to wait
    if (p) *p = 1234;
    return SCE_KERNEL_START_SUCCESS;
}
int module_stop(SceSize size, const void* args) { int* p = size == 4 ? *(int**)args : 0; if (p) *p = 4321; return SCE_KERNEL_STOP_SUCCESS; }
