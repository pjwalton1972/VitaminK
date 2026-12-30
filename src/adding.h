// SPDX-License-Identifier: GPL-3.0-or-later
// Adding a game that its owner has taken off their Vita, decrypted: from a folder, a .zip or a .7z (whole or in parts).
// What each thing is comes from what's in it and around it, so it needn't be laid out as VitaminK keeps it.
#pragma once
#include "common.h"
#include <atomic>
#include <functional>

struct Adding {
    std::atomic<u64> done{0}, all{0}; std::atomic<bool> stop{false}; // bytes, for showing how far it's got
};
struct Added { std::string id, path, text; bool ready = false, which = false; }; // which: it can't tell what game these belong to, so call again with one (and nothing in `from`)
Added add_game(const std::string& from, const std::string& data, const std::string& id, Adding& progress);
std::string check_archive(const std::string& path);   // a .psarc: nothing if it's all there
bool unwanted(const std::string& path);               // a licence, or some other thing that's no part of what a game needs
bool still_locked(const std::string& path);           // a data file that isn't what its name says. (Programs don't count: they have a lock of their own)
bool locked_program(const Bytes& b);                  // one with any encrypted part
