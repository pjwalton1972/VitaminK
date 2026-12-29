// SPDX-License-Identifier: GPL-3.0-or-later
// Bringing in the user's own system files, copied off their Vita: what a folder holds, and keeping it.
#pragma once
#include "common.h"

struct SystemFiles {
    struct Item { std::string from, to; };             // `to` is under the data folder
    std::vector<Item> fonts, old_fonts, modules;       // ready to keep
    std::vector<std::string> encrypted, unreadable;    // names only
    bool latin = false, japanese = false, korean = false, chinese = false; size_t looked_at = 0; bool too_many = false;
};
SystemFiles look_through(const std::string& folder);
// Copies what's good into the data folder, and says how it went in plain words. Nothing there already is lost if a copy fails.
std::string import_folder(const std::string& folder, const std::string& data);
std::string imported(const std::string& data);         // what's there now
