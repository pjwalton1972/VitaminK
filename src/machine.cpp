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
