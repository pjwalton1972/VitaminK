// SPDX-License-Identifier: GPL-3.0-or-later
#include "hle.h"
#include <sstream>

struct NidRow { u32 lib, nid; const char *lib_name, *name; };
static const NidRow NIDS[] = {
#include "../generated/nids.inc"
};
static const NidRow* row(u32 lib, u32 nid) {
    static const auto idx = [] { std::unordered_map<u64, const NidRow*> m; for (auto& r : NIDS) m[Linker::key(r.lib, r.nid)] = &r; return m; }();
    auto it = idx.find(Linker::key(lib, nid));
    return it == idx.end() ? nullptr : it->second;
}

Hle::Hle(Env& e, Linker& l) : env_(e), linker_(l) {
    register_threads(*this); register_system(*this); register_io(*this); register_devices(*this); register_rtc(*this); register_audio(*this); register_services(*this); register_gxm(*this); register_sas(*this); register_atrac(*this); register_dialogs(*this); register_net(*this); register_http(*this); register_fonts(*this); register_fios(*this); register_ngs(*this); register_saves(*this); register_np(*this); register_online(*this); register_online(*this); register_films(*this); register_reels(*this); register_pictures(*this); register_gestures(*this); register_fibers(*this); register_mono(*this);
}
void Hle::bind(const char* lib, const char* names, Fn fn) {
    static const auto idx = [] { std::unordered_map<std::string, const NidRow*> m; for (auto& r : NIDS) m[std::string(r.lib_name) + ":" + r.name] = &r; return m; }();
    std::istringstream s(names); std::string n;
    while (s >> n) {
        auto it = idx.find(std::string(lib) + ":" + n);
        if (it == idx.end() && n.size() == 8 && n.find_first_not_of("0123456789abcdef") == n.npos) { table_[Linker::key(u32(std::stoul(lib, nullptr, 16)), u32(std::stoul(n, nullptr, 16)))] = fn; continue; } // one with no known name
        if (it == idx.end()) throw Error(fmt("no such function: %s:%s", lib, n.c_str())); // a typo of ours
        table_[Linker::key(it->second->lib, it->second->nid)] = fn;
    }
}
std::string Hle::name(u32 lib, u32 nid) const {
    auto r = row(lib, nid);
    return r ? fmt("%s:%s", r->lib_name, r->name) : fmt("%08x:%08x", lib, nid);
}
void Hle::call(u32 i) {
    static const Fn none;
    if (auto it = internal_.find(i); i >= INTERNAL && it != internal_.end()) {
        try { it->second(env_); } catch (const std::exception& e) { env_.kernel.fault(e.what(), env_.cpu.regs()[15]); }
        return;
    }
    if (i >= linker_.imports.size()) return env_.kernel.fault(fmt("unknown system call %u", i), env_.cpu.regs()[15]);
    if (fast_.size() < linker_.imports.size()) fast_.resize(linker_.imports.size());
    const Import& imp = linker_.imports[i];
    if (!fast_[i]) {
        auto it = table_.find(Linker::key(imp.library, imp.nid));
        fast_[i] = it == table_.end() ? &none : &it->second;
        const std::string n = name(imp.library, imp.nid); willing_.resize(fast_.size()); willing_[i] = (n.size() > 2 && !n.compare(n.size() - 2, 2, "CB")) || n.find("CB200") != n.npos || n.find("CheckCallback") != n.npos;
    }
    auto& r = env_.cpu.regs(); Thread& me = *env_.kernel.current; me.willing = 0;
    if (i < willing_.size() && willing_[i]) {
        u32 stub = r[15]; if (env_.mem.read<u32>(stub) != (0xEF000000 | i)) stub -= 4;
        if (env_.kernel.due(me) && call_back(stub)) return;
        me.willing = stub; for (u32 k = 0; k < 4; k++) me.asked[k] = r[k];
    }
    if (g_log_level >= Log::Trace)
        logf(Log::Trace, "%-16s %s(%x, %x, %x, %x) from %x", env_.kernel.current->name.c_str(), name(imp.library, imp.nid).c_str(), r[0], r[1], r[2], r[3], r[14]);
    if (!*fast_[i]) {
        std::string n = name(imp.library, imp.nid);
        if (!missing[n]++) logf(Log::Warn, "not implemented: %s (from %s)", n.c_str(), linker_.where(r[14]).c_str());
        r[0] = 0;
        return;
    }
    // Exceptions mustn't unwind through recompiled code, so they stop here.
    try { (*fast_[i])(env_); }
    catch (const std::exception& e) { env_.kernel.fault(fmt("%s: %s", name(imp.library, imp.nid).c_str(), e.what()), r[15]); }
}

// Callbacks are called just before the wait that lets them in:  loop: svc next; blx ip; b loop;  end: pop {r0-r3, ip, lr}; bx ip (to the same call again)
static constexpr u32 SVC_CALL_BACK = Hle::INTERNAL + 0x50;
bool Hle::call_back(u32 stub) {
    Env& e = env_; auto& r = e.cpu.regs();
    if (!called_back_) {
        const u32 code[] = {0xEF000000 | SVC_CALL_BACK, 0xE12FFF3C, 0xEAFFFFFC, 0xE8BD500F, 0xE12FFF1C};
        called_back_ = e.mem.allocate(0x1000, "callbacks"); if (!called_back_) return false; std::memcpy(e.mem.host(called_back_, sizeof code), code, sizeof code); e.cpu.invalidate(called_back_, sizeof code);
        add_internal(SVC_CALL_BACK, [this](Env& e) {
            auto& r = e.cpu.regs(); Kernel& k = e.kernel; Thread& t = *k.current; if (t.calling && r[0]) k.callbacks.erase(t.calling); // (it wants no more)
            t.calling = 0;
            for (auto& [id, c] : k.callbacks) if (c.thread == t.uid && c.times) { r[0] = id; r[1] = c.times; r[2] = c.argument; r[3] = c.common; r[12] = c.function; c.times = 0; t.calling = id; return; }
            r[12] = called_back_ + 12; });
    }
    const u32 keep[6] = {r[0], r[1], r[2], r[3], stub, r[14]}; r[13] -= 24; for (u32 k = 0; k < 6; k++) e.mem.write<u32>(r[13] + k * 4, keep[k]);
    r[14] = called_back_; return true; // (after the call there's only a "bx lr")
}

std::string guest_format(Env& e, const std::string& f, Args a) {
    std::string out;
    for (size_t i = 0; i < f.size(); i++) {
        if (f[i] != '%') { out += f[i]; continue; }
        std::string spec = "%"; int longs = 0;
        for (i++; i < f.size() && strchr("-+ #0123456789.*hljztL", f[i]); i++) {
            if (f[i] == '*') spec += std::to_string(i32(a.word()));
            else if (f[i] == 'l') longs++;
            else if (f[i] == 'j' || f[i] == 'L') longs = 2;
            else if (!strchr("zt", f[i])) spec += f[i];
        }
        if (i >= f.size() || spec.size() > 40) break;
        char c = f[i];
        if (strchr("diuoxXc", c)) {
            if (longs >= 2) out += fmt((spec + "ll" + c).c_str(), (long long)a.dword()); else out += fmt((spec + c).c_str(), a.word());
        } else if (strchr("fFeEgGaA", c)) { u64 v = a.dword(); double d; std::memcpy(&d, &v, 8); out += fmt((spec + c).c_str(), d); }
        else if (c == 's') { u32 p = a.word(); out += fmt((spec + "s").c_str(), p ? e.mem.cstr(p, 65536).c_str() : "(null)"); }
        else if (c == 'p') out += fmt("0x%08x", a.word());
        else if (c == '%') out += '%';
    }
    return out;
}
