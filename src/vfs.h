// SPDX-License-Identifier: GPL-3.0-or-later
// The Vita's file systems. app0: is the running program's package, read-only;
// ux0: and friends are folders on the host.
#pragma once
#include "formats.h"
#include <filesystem>

struct FileInfo { bool dir = false; u64 size = 0; i64 mtime = 0; std::string name; bool fixed = false; };

class Vfs {
public:
    std::shared_ptr<Zip> package;             // app0:
    std::vector<std::filesystem::path> folders; // or app0: is one of these, the first that has the file: a game's patch, then the game
    std::string title_id, not_there;      // (the second: the last of the program's own files that it asked for and doesn't have)
    std::filesystem::path data;               // holds ux0/, uma0/ ...

    struct File {
        FILE* f = nullptr; Bytes bytes; u64 pos = 0; bool tty = false, readable = true, writable = false, append = false; FileInfo info;
        ~File() { if (f) fclose(f); }
    };
    // These return 0 or an SCE error code.
    u32 open(const std::string& path, u32 flags, std::shared_ptr<File>& out);
    u32 stat(const std::string& path, FileInfo& out);
    u32 list(const std::string& path, std::vector<FileInfo>& out);
    u32 mkdir(const std::string& path); u32 remove(const std::string& path, bool dir); u32 rename(const std::string& a, const std::string& b);
    struct Where { bool ok = false, app = false, system = false; std::string dev, rel; std::filesystem::path host; };
    Where resolve(const std::string& path) const;
    std::filesystem::path in_app(const std::string& rel) const; // nothing if it isn't there
    bool in_app_exists(const std::string& rel) const { return package ? package->has(rel) : !in_app(rel).empty(); }
};
constexpr u32 io_error(int e) { return 0x80010000u | u32(e); }
