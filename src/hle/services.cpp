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
        // As a Vita from where the game was sold would have them.
        case 1: v.write(e, e.speaks()); return 0;                      // language
        case 2: v.write(e, e.region() == 'J' || e.region() == 'A' ? 0 : 1); return 0; // which button is Enter: O in Asia, X everywhere else
        case 4: v.write(e, e.region() == 'U' ? 2 : e.region() == 'E' ? 1 : 0); return 0; case 5: v.write(e, e.region() != 'U'); return 0; // month, day or year first; 24-hour
        case 6: v.write(e, 0); return 0; case 7: v.write(e, 0); return 0; // time zone, summer time
        default: return 0x80100600; } });
    h.add(U, "sceAppUtilSystemParamGetString", +[](Env& e, u32 id, u32 p, u32 n) -> u32 { static const char NAME[] = "VitaminK"; if (id != 3 || !p || n < sizeof NAME) return 0x80100600; std::memcpy(e.mem.host(p, sizeof NAME), NAME, sizeof NAME); return 0; });
    // Whether it was bought as a trial (1) or the whole game (3), which is on its licence: as most games have it, neither.
    h.add(U, "sceAppUtilAppParamGetInt", +[](Env& e, u32 id, Ptr<u32> v) -> u32 { if (id || !v) return 0x80100600; v.write(e, 0); return 0; });
    h.add(U, "sceAppUtilBgdlGetStatus", +[](Env& e, u32 p) -> u32 { if (!p) return 0x80100600; std::memset(e.mem.host(p, 0x2C), 0, 0x2C); return 0; }); // nothing's being downloaded
    // Nothing starts the program in a special way, or changes the bar at the top of the screen.
    h.add(U, "sceAppUtilReceiveAppEvent sceAppUtilAppEventParseLiveArea", +[](Env&, u32, u32) { return 0x80100600u; });
    h.add("SceAppMgr", "sceAppMgrSetInfobarState", +[](Env&, u32, u32, u32) { return 0u; });
    h.add("cae9ace6", "023eaa62", +[](Env&) { return 0u; }); // (it has no name that's known, and nothing's been seen to call it)
    // Only system programs may ask this, and some libraries use it to tell whether they're in one.
    h.add("SceAppMgrUser", "sceAppMgrGetBudgetInfo", +[](Env&) { return 0x80800003u; });
    h.add("SceAppMgrUser", "_sceAppMgrGetAppState", +[](Env& e, u32 p, u32 n, u32) { if (!p || n < 12 || n > 0x80) return 0x80800003u; std::memset(e.mem.host(p, n), 0, n); return 0u; }); // nothing waiting, and nothing in front of it
    h.add("SceAppMgrUser", "sceAppMgrReceiveSystemEvent", +[](Env&, u32) { return 0x80802013u; });
    h.add("SceAppMgrUser", "sceAppMgrReceiveEventNum", +[](Env& e, Ptr<u32> n) { if (n) n.write(e, 0); return 0u; });
    h.add("SceAppMgrUser", "sceAppMgrLoadExec", +[](Env& e, Str path, Ptr<u32> args, u32) -> u32 { // doesn't return, if it's there
        std::string p = path.get(e); if (size_t i = p.find(':'); i != p.npos) { if (p.compare(0, 5, "app0:")) return 0x80802013; p.erase(0, i + 1); }
        while (!p.empty() && p[0] == '/') p.erase(0, 1);
        if (p.empty() || p.find("..") != p.npos || !e.vfs.in_app_exists(p)) return 0x80010002;
        e.next = p; e.next_args.clear(); if (args) for (u32 i = 0; i < 64; i++) { u32 a = args.read(e, i); if (!a) break; e.next_args.push_back(e.mem.cstr(a)); }
        logf(Log::Info, "handing over to %s, with %zu arguments", p.c_str(), e.next_args.size()); e.kernel.exit_code = 0; e.kernel.stop = Kernel::Stop::Exit; e.cpu.stop(); return 0; });
    h.add("SceAppMgr", "sceAppMgrAcquireBgmPort sceAppMgrReleaseBgmPort", +[](Env&) { return 0u; });
    h.add("SceAppMgrUser", "sceAppMgrAppParamGetString", +[](Env& e, u32, u32 id, u32 p, u32 n) -> u32 {
        std::string s = id == 9 ? "" : id == 12 ? e.vfs.title_id : ""; if (s.empty() || s.size() >= n) return 0x80800003; std::memcpy(e.mem.host(p, n), s.c_str(), s.size() + 1); return 0; });
    h.add(U, "sceAppUtilMusicMount sceAppUtilMusicUmount sceAppUtilPhotoMount sceAppUtilPhotoUmount", +[](Env&) { return 0u; });
    // There's no PS button here to stop anyone pressing, and nothing to tell them about the power.
    h.add("SceShellUtil", "sceShellUtilInitEvents sceShellUtilRegisterEventHandler sceShellUtilLock sceShellUtilUnlock", +[](Env&) { return 0u; });
    h.add(P, "scePowerRegisterCallback scePowerUnregisterCallback", +[](Env&, u32) { return 0u; });
    h.add("SceShutterSound", "sceShutterSoundPlay", +[](Env&, u32) { return 0u; }); // (the sound of a camera: there isn't one)
    h.add("SceSharedFb", "_sceSharedFbOpen", +[](Env&) { return 0x80020005u; });
    h.add("SceCtrl", "sceCtrlGetControllerPortInfo", +[](Env& e, u32 p) { std::memset(e.mem.host(p, 16), 0, 16); e.mem.write<u8>(p, 1); return 0u; });
    h.add("SceCtrl", "sceCtrlGetWirelessControllerInfo", +[](Env& e, u32 p) -> u32 { if (!p) return 0x80340001; std::memset(e.mem.host(p, 16), 0, 16); return 0; }); // none
    h.add("SceCtrl", "sceCtrlIsMultiControllerSupported", +[](Env&) { return 0u; });
}
