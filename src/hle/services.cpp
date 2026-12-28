// SPDX-License-Identifier: GPL-3.0-or-later
// Small services that programs expect to find: power, system modules, settings.
#include "hle.h"

void register_services(Hle& h) {
    const char *P = "ScePower", *M = "SceSysmodule", *U = "SceAppUtil";
    h.add(P, "scePowerSetArmClockFrequency scePowerSetBusClockFrequency scePowerSetGpuClockFrequency scePowerSetGpuXbarClockFrequency scePowerSetConfigurationMode scePowerSetUsingWireless", +[](Env&, u32) { return 0u; });
    h.add(P, "scePowerGetArmClockFrequency", +[](Env&) { return 444u; });
    h.add(P, "scePowerGetBusClockFrequency scePowerGetGpuClockFrequency", +[](Env&) { return 222u; });
    h.add(P, "scePowerGetGpuXbarClockFrequency", +[](Env&) { return 166u; });
    h.add(P, "scePowerIsBatteryExist", +[](Env&) { return 1u; });
    h.add(P, "scePowerIsBatteryCharging scePowerIsLowBattery scePowerIsPowerOnline scePowerIsSuspendRequired scePowerIsRequest", +[](Env&) { return 0u; });
    h.add(P, "scePowerGetBatteryLifePercent", +[](Env&) { return 100u; });
    h.add(P, "scePowerGetBatteryLifeTime", +[](Env&) { return 300u; });
    // Everything we have is always there. Nothing else is, but the calls themselves will say so.
    h.add(M, "sceSysmoduleLoadModule sceSysmoduleUnloadModule sceSysmoduleIsLoaded sceSysmoduleLoadModuleInternal sceSysmoduleUnloadModuleInternal sceSysmoduleIsLoadedInternal", +[](Env&, u32) { return 0u; });
    h.add(U, "sceAppUtilInit sceAppUtilShutdown", +[](Env&) { return 0u; });
    h.add(U, "sceAppUtilSystemParamGetInt", +[](Env& e, u32 id, Ptr<u32> v) -> u32 {
        switch (id) {
        case 1: v.write(e, 18); return 0;                              // language: British English
        case 2: v.write(e, 1); return 0;                               // X is Enter
        case 4: v.write(e, 1); return 0; case 5: v.write(e, 1); return 0; // day-month-year, 24-hour
        case 6: v.write(e, 0); return 0; case 7: v.write(e, 0); return 0; // time zone, summer time
        default: return 0x80100600; } });
    h.add("SceCtrl", "sceCtrlGetControllerPortInfo", +[](Env& e, u32 p) { std::memset(e.mem.host(p, 16), 0, 16); e.mem.write<u8>(p, 1); return 0u; });
    h.add("SceCtrl", "sceCtrlIsMultiControllerSupported", +[](Env&) { return 0u; });
}
