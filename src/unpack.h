// SPDX-License-Identifier: GPL-3.0-or-later
// Taking big archives apart a piece at a time, without holding them in memory.
#pragma once
#include "common.h"
#include <functional>
#include <memory>

struct Packed { std::string name; u64 size = 0; };
class Archive {
public:
    virtual ~Archive() = default;
    const std::vector<Packed>& files() const { return files_; } // no folders
    // Each file in turn: `begin` says whether it's wanted, then `data` gets it in pieces, then `end`. Throws Error if it's damaged.
    struct To { std::function<bool(size_t)> begin; std::function<void(const u8*, size_t)> data; std::function<void()> end; };
    virtual void unpack(const To& to) = 0;
protected:
    std::vector<Packed> files_;
};
bool looks_packed(const std::string& name);                    // by its name: .zip, .vpk, .7z, or the first part of one
std::unique_ptr<Archive> open_archive(const std::string& path); // throws Error
