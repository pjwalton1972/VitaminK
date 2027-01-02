// SPDX-License-Identifier: GPL-3.0-or-later
// Loading a module into guest memory, relocating it, and linking its imports.
#pragma once
#include "formats.h"
#include "memory.h"
#include <functional>
#include <unordered_map>

struct Import { u32 library, nid; std::string library_name; };

struct Module {
    std::string name; u32 uid = 0;
    struct Seg { u32 vaddr, base, size; };
    std::vector<Seg> segs;
    u32 start = 0, stop = 0, tls_start = 0, tls_filesz = 0, tls_memsz = 0;
    u32 process_param = 0, unwind[4]{};            // where its tables for C++ exceptions start and end
};

class Linker {
public:
    explicit Linker(Memory& m) : mem(m) {}
    Module& load(const Elf& elf);
    std::vector<std::string> wants(const Module& m) const; // the libraries it needs that nothing loaded so far has
    void unload(Module& m);           // and whatever used it is without it, until something else has the same
    std::function<void(u32 at, u32 bytes)> changed; // code that was there has been written over
    void link(Module& m);             // after everything it needs has been loaded
    std::string where(u32 addr) const;  // "module+offset", for people
    static constexpr u64 key(u32 lib, u32 nid) { return u64(lib) << 32 | nid; }

    std::vector<Import> imports;        // indexed by the number in each stub's SVC
    std::vector<std::unique_ptr<Module>> modules;
    // Which exports of real modules we'd rather handle ourselves.
    std::function<bool(u32 lib, u32 nid)> prefer_hle = [](u32, u32) { return false; };
private:
    struct Pending { u32 stub; Import imp; };
    void relocate(Module& m, const Bytes& rel);
    void apply(Module& m, u32 code, u32 seg, u32 off, u32 value);
    Memory& mem;
    u32 variable(const Import& i);     // where one of the system's own variables is
    std::unordered_map<u64, u32> exports_, variables_;
    std::unordered_map<u64, u32> index_;
    std::vector<Pending> stubs_;       // every one there is, in case a library comes (or goes) later
    void join(const Pending& p);
    void place(Module& m, const Pending& p); // tells the module where a variable is
    std::vector<std::pair<Module*, Pending>> late_; // the variables that weren't there when they were wanted
    std::map<const Module*, std::vector<Pending>> pending_, variables_wanted_; // (for a variable, "stub" is the list of places that want it)
};
