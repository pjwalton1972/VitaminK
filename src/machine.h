// SPDX-License-Identifier: GPL-3.0-or-later
// A whole Vita: what a front end creates and drives.
#pragma once
#include <set>
#include "hle/hle.h"

class Machine {
public:
    explicit Machine(std::string data_dir = "");
    void load(const std::string& path, const std::string& program = "eboot.bin", const std::vector<std::string>& args = {}); // .vpk, .self, .velf or a game's folder; and which program in it
    void run();                              // until the program ends or each_frame says stop
    std::string title;
    bool real_modules = true;                // use Sony's own, where the user's brought them in from their Vita

private:
    bool bring(const std::string& library, std::vector<Module*>& loaded);
    void bring_own(Module& m, std::vector<Module*>& loaded); // the libraries that a game carries with it
    std::set<std::string> brought; // the libraries that are Sony's
public:
    Memory mem; Linker linker{mem}; Cpu cpu{mem}; Kernel kernel{mem, cpu, linker}; Vfs vfs; Env env{mem, cpu, kernel, vfs}; Hle hle{env, linker};
};
