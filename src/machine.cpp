// SPDX-License-Identifier: GPL-3.0-or-later
#include "machine.h"
#include <chrono>

Machine::Machine(std::string data_dir) {
    vfs.data = std::move(data_dir);
    cpu.on_svc = [this](u32 n) {
        if (n == Kernel::SVC_THREAD_RETURN) kernel.exit_current(cpu.regs()[0], false); else hle.call(n);
    };
    cpu.on_fault = [this](u32 pc, const std::string& what) { kernel.fault(what, pc); };
}
// Sony's own module for a library, if it's there with all that it needs. The rest is ours.
bool Machine::bring(const std::string& library, std::vector<Module*>& loaded) {
    static const std::map<std::string, std::string> FILES = {{"ScePgf", "libpgf"}, {"ScePvf", "libpvf"}, {"SceFt2", "libSceFt2"}}, NEEDS = {{"ScePvf", "SceFt2"}};
    auto f = FILES.find(library); if (f == FILES.end() || vfs.data.empty()) return false;
    if (brought.count(library)) return true;
    auto path = [&](const std::string& n) { return vfs.data / "vs0/sys/external" / (n + ".suprx"); }; std::error_code e;
    if (!std::filesystem::exists(path(f->second), e)) return false;
    if (auto n = NEEDS.find(library); n != NEEDS.end() && !bring(n->second, loaded)) { logf(Log::Info, "%s needs %s, which isn't here", f->second.c_str(), n->second.c_str()); return false; }
    try {
        Module& m = linker.load(parse_executable(read_file(path(f->second).string()))); loaded.push_back(&m); brought.insert(library);
        logf(Log::Info, "using Sony's own %s", f->second.c_str()); return true;
    } catch (const Error& x) { logf(Log::Error, "%s: %s", f->second.c_str(), x.what()); return false; }
}
void Machine::load(const std::string& path) {
    Bytes d = read_file(path);
    title = std::filesystem::path(path).stem().string();
    if (rd<u16>(d, 0) == 0x4B50) {
        vfs.package = std::make_shared<Zip>(std::move(d));
        if (vfs.package->has("sce_sys/param.sfo")) {
            auto sfo = parse_sfo(vfs.package->read("sce_sys/param.sfo"));
            if (sfo.count("TITLE")) title = sfo["TITLE"];
            vfs.title_id = sfo["TITLE_ID"];
        }
        d = vfs.package->read("eboot.bin");
    }
    Module& m = linker.load(parse_executable(d));
    std::vector<Module*> also; if (real_modules) for (auto& w : linker.wants(m)) bring(w, also);
    for (Module* x : also) linker.link(*x);
    linker.link(m);
    logf(Log::Info, "loaded %s: %zu segments, %zu imports", m.name.c_str(), m.segs.size(), linker.imports.size());
    if (!m.start) throw Error("the program has no entry point");

    int prio = 160; u32 stack = 0x40000;
    if (u32 p = m.process_param; p && mem.read<u32>(p) >= 0x1C) { // the program can ask for something else
        if (u32 a = mem.read<u32>(p + 0x14)) prio = mem.read<i32>(a);
        if (u32 a = mem.read<u32>(p + 0x18)) stack = mem.read<u32>(a);
    }
    u32 error = 0;
    Thread* t = kernel.create_thread(m.name, m.start, prio, stack, 0x80000000, 0, error);
    if (!t) throw Error(fmt("couldn't start the main thread (%08x)", error));
    kernel.start_thread(*t, 0, 0);
}
void Machine::run() {
    if (kernel.real_time) {
        using namespace std::chrono;
        env.unix_start = u64(duration_cast<microseconds>(system_clock::now().time_since_epoch()).count()) - kernel.now();
    }
    kernel.run();
}
