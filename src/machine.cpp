// SPDX-License-Identifier: GPL-3.0-or-later
#include "machine.h"
#include <chrono>
#include <algorithm>
#include <cstring>
#include <memory>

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
// What a game brings in its sce_module folder: found by the libraries it's asked for, each after whatever it needs itself.
void Machine::bring_own(Module& m, std::vector<Module*>& loaded) {
    static const std::map<std::string, std::string> FILES = {{"SceLibc", "libc"}, {"SceLibm", "libc"}, {"SceLibstdcxx", "libc"}, {"SceLibcGcc", "libc"}, {"SceFios2", "libfios2"}, {"SceUlt", "libult"}, {"SceFace", "libface"}, {"SceSmart", "libsmart"}};
    for (auto& w : linker.wants(m)) {
        auto f = FILES.find(w); if (f == FILES.end() || brought.count(f->second)) continue;
        std::string name = "app0:sce_module/" + f->second + ".suprx"; std::shared_ptr<Vfs::File> file; Bytes d;
        if (vfs.open(name, 1, file)) { env.problem(fmt("The game needs %s, which isn't in its folder.", name.substr(5).c_str())); continue; }
        if (file->f) { fseeko(file->f, 0, SEEK_END); d.resize(size_t(ftello(file->f))); fseeko(file->f, 0, SEEK_SET); if (fread(d.data(), 1, d.size(), file->f) != d.size()) throw Error("couldn't read " + name); } else d = file->bytes;
        brought.insert(f->second); Module& x = linker.load(parse_executable(d)); bring_own(x, loaded); loaded.push_back(&x);
        logf(Log::Info, "using the program's own %s", f->second.c_str());
    }
}
// Is all of an archive there? It starts with a list of what's in it and where, so one that was cut short can be told.
static std::string check_archive(const std::filesystem::path& p) {
    std::error_code ec; const u64 size = std::filesystem::file_size(p, ec); std::unique_ptr<FILE, int (*)(FILE*)> f(fopen(p.c_str(), "rb"), fclose); u8 h[32];
    if (ec || !f) return "can't be read";
    if (fread(h, 1, 32, f.get()) != 32 || std::memcmp(h, "PSAR", 4)) return "isn't the kind of file it should be";
    auto n = [](const u8* b, u32 k) { u64 v = 0; while (k--) v = v << 8 | *b++; return v; };
    const u64 each = n(h + 16, 4), count = n(h + 20, 4), flags = n(h + 28, 4); if (flags & 4 || each < 30 || each > 64 || count > 1000000) return "";
    Bytes list(size_t(each * count)); if (fread(list.data(), 1, list.size(), f.get()) != list.size()) return "isn't all there: it was cut short";
    u64 last = 0; for (u64 i = 0; i < count; i++) last = std::max(last, n(&list[size_t(i * each + 25)], 5));
    return last < size ? "" : fmt("isn't all there: it's %.2f GB, and should be at least %.2f GB", double(size) / 1e9, double(last) / 1e9);
}
void Machine::load(const std::string& given) {
    std::string path = given; namespace fs = std::filesystem;
    title = fs::path(path).stem().string();
    if (std::error_code ec; fs::is_directory(path, ec)) { // a game, as it is on the Vita: app/ID, with patch/ID beside it if it has one
        fs::path top = fs::weakly_canonical(path); std::string id = top.filename().string(); fs::path patch = top.parent_path().parent_path() / "patch" / id;
        if (fs::is_directory(patch, ec)) vfs.folders.push_back(patch);
        vfs.folders.push_back(top); vfs.title_id = id; title = id; FileInfo i;
        for (auto& f : vfs.folders) if (fs::exists(f / "sce_sys/param.sfo", ec)) try { auto sfo = parse_sfo(read_file((f / "sce_sys/param.sfo").string())); if (sfo.count("TITLE_ID")) vfs.title_id = sfo["TITLE_ID"]; if (sfo.count("TITLE")) title = sfo["TITLE"]; break; } catch (const Error&) {}
        for (auto& f : vfs.folders) { // what's there, for when something's missing
            logf(Log::Info, "in %s:", f.string().c_str()); int n = 0;
            for (auto x = fs::recursive_directory_iterator(f, fs::directory_options::skip_permission_denied, ec); !ec && x != fs::recursive_directory_iterator() && n < 80; x.increment(ec)) { std::error_code e2; if (x.depth() > 1) { x.disable_recursion_pending(); continue; } n++; bool dir = x->is_directory(e2); logf(Log::Info, "  %s%s", fs::relative(x->path(), f, e2).string().c_str(), dir ? "/" : fmt("  %llu", (unsigned long long)x->file_size(e2)).c_str()); }
        }
        for (auto& f : vfs.folders) for (auto& x : fs::directory_iterator(f, ec)) if (x.path().extension() == ".psarc") if (std::string bad = check_archive(x.path()); !bad.empty()) env.problem(fmt("%s %s.", x.path().filename().c_str(), bad.c_str()));
        path.clear(); for (auto& f : vfs.folders) if (fs::exists(f / "eboot.bin", ec)) { path = (f / "eboot.bin").string(); break; }
        if (path.empty()) throw Error("there's no eboot.bin in that folder");
    }
    Bytes d = read_file(path);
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
    std::vector<Module*> also; bring_own(m, also); if (real_modules) for (auto& w : linker.wants(m)) bring(w, also);
    for (Module* x : also) linker.link(*x);
    linker.link(m);
    logf(Log::Info, "loaded %s: %zu segments, %zu imports", m.name.c_str(), m.segs.size(), linker.imports.size());
    if (!m.start) throw Error("the program has no entry point");
    for (auto& x : linker.modules) logf(Log::Info, "%s at %08x, starts at %08x", x->name.c_str(), x->segs.empty() ? 0 : x->segs[0].base, x->start);

    int prio = 160; u32 stack = 0x40000;
    if (u32 p = m.process_param; p && mem.read<u32>(p) >= 0x1C) { // the program can ask for something else
        if (u32 a = mem.read<u32>(p + 0x14)) prio = mem.read<i32>(a);
        if (u32 a = mem.read<u32>(p + 0x18)) stack = mem.read<u32>(a);
    }
    u32 error = 0;
    Thread* t = kernel.create_thread(m.name, m.start, prio, stack, 0x80000000, 0, error);
    if (!t) throw Error(fmt("couldn't start the main thread (%08x)", error));
    // Libraries are started before the program is, one after another, each on a thread of its own that ends when it's done.
    if (vfs.folders.empty()) also.clear(); // (Sony's font libraries do without)
    std::function<void()> next = [this, t] { kernel.start_thread(*t, 0, 0); };
    for (size_t i = also.size(); i--;) if (Module* x = also[i]; x->start) next = [this, x, next] {
        u32 error = 0; Thread* s = kernel.create_thread(x->name, x->start, 160, 0x10000, 0, 0, error); if (!s) throw Error("couldn't start " + x->name);
        s->delete_on_exit = true; s->then = next; kernel.start_thread(*s, 0, 0);
    };
    next();
}
void Machine::run() {
    if (kernel.real_time) {
        using namespace std::chrono;
        env.unix_start = u64(duration_cast<microseconds>(system_clock::now().time_since_epoch()).count()) - kernel.now();
    }
    kernel.run();
}
