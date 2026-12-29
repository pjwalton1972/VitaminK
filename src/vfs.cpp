// SPDX-License-Identifier: GPL-3.0-or-later
#include "vfs.h"
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>
namespace fs = std::filesystem;
// (the Vita's numbers for these are the traditional ones)
static u32 host_error(int e) { return io_error(e == ENOTEMPTY ? 90 : e); }

Vfs::Where Vfs::resolve(const std::string& path) const {
    Where w; size_t c = path.find(':');
    if (c == std::string::npos) return w;
    w.dev = path.substr(0, c);
    // Tidied here, so nothing can climb out of its own device.
    std::vector<std::string> parts; std::string cur;
    for (size_t i = c + 1; i <= path.size(); i++) {
        if (i < path.size() && path[i] != '/' && path[i] != '\\') { cur += path[i]; continue; }
        if (cur == "..") { if (!parts.empty()) parts.pop_back(); }
        else if (!cur.empty() && cur != ".") parts.push_back(cur);
        cur.clear();
    }
    size_t skip = 0;
    if (w.dev == "app0") w.app = true;
    else if (w.dev == "ux0" && parts.size() >= 2 && parts[0] == "app" && parts[1] == title_id) { w.app = true; skip = 2; }
    for (size_t i = skip; i < parts.size(); i++) w.rel += (w.rel.empty() ? "" : "/") + parts[i];
    if (w.app) { w.ok = package != nullptr; return w; }
    static const char* devs[] = {"ux0", "ur0", "uma0", "imc0", "savedata0", "cache0", "sa0", "vs0"};
    for (auto d : devs) if (w.dev == d) { w.ok = !data.empty(); w.host = w.rel.empty() ? data / w.dev : data / w.dev / w.rel; }
    w.system = w.dev == "sa0" || w.dev == "vs0";
    std::error_code ec;
    if (w.ok && w.dev == "ux0") fs::create_directories(data / "ux0/data", ec); // every Vita has one
    if (w.ok && !w.system) fs::create_directories(data / w.dev, ec);
    return w;
}
u32 Vfs::stat(const std::string& path, FileInfo& o) {
    Where w = resolve(path);
    if (!w.ok) return io_error(ENODEV);
    if (w.app) {
        if (w.rel.empty()) { o.dir = true; return 0; }
        auto& es = package->entries();
        if (auto it = es.find(w.rel); it != es.end()) { o.size = it->second.usize; return 0; }
        auto it = es.lower_bound(w.rel + "/");
        if (it != es.end() && it->first.compare(0, w.rel.size() + 1, w.rel + "/") == 0) { o.dir = true; return 0; }
        return io_error(ENOENT);
    }
    struct ::stat s;
    if (::stat(w.host.c_str(), &s)) return host_error(errno);
    o.dir = S_ISDIR(s.st_mode); o.size = o.dir ? 0 : s.st_size; o.mtime = s.st_mtime;
    return 0;
}
u32 Vfs::open(const std::string& path, u32 flags, std::shared_ptr<File>& out) {
    auto f = std::make_shared<File>();
    f->readable = flags & 1; f->writable = flags & 2;
    if (path.compare(0, 4, "tty0") == 0) { f->tty = true; out = f; return 0; }
    Where w = resolve(path);
    if (!w.ok) return io_error(ENODEV);
    FileInfo i; u32 r = stat(path, i);
    if (!r && i.dir) return io_error(EISDIR);
    if (w.app) {
        if (flags & 2) return io_error(EACCES); // (even if it isn't there)
        if (r) return r;
        f->bytes = package->read(w.rel);
    } else {
        if (w.system && flags & 2) return io_error(EROFS);
        bool creat = flags & 0x200, trunc = flags & 0x400, excl = flags & 0x800;
        if (r && !creat) return r;
        if (!r && creat && excl) return io_error(EEXIST);
        const char* mode = (r || (trunc && f->writable)) ? "w+b" : f->writable ? "r+b" : "rb";
        if (!(f->f = fopen(w.host.c_str(), mode))) return host_error(errno);
        f->append = flags & 0x100;
    }
    f->info = i; out = f;
    return 0;
}
u32 Vfs::list(const std::string& path, std::vector<FileInfo>& out) {
    FileInfo d; if (u32 r = stat(path, d)) return r;
    if (!d.dir) return io_error(ENOTDIR);
    Where w = resolve(path);
    if (w.app) {
        std::string pre = w.rel.empty() ? "" : w.rel + "/", last;
        for (auto& [n, e] : package->entries()) {
            if (n.compare(0, pre.size(), pre) || n.size() == pre.size()) continue;
            std::string rest = n.substr(pre.size()); size_t s = rest.find('/');
            std::string name = rest.substr(0, s);
            if (name == last) continue;
            last = name;
            out.push_back({s != std::string::npos, s == std::string::npos ? e.usize : 0, 0, name});
        }
        return 0;
    }
    std::error_code ec;
    for (auto& e : fs::directory_iterator(w.host, ec)) {
        FileInfo i; i.name = e.path().filename().string();
        if (!stat(path + "/" + i.name, i)) out.push_back(i);
    }
    return 0;
}
u32 Vfs::mkdir(const std::string& p) {
    Where w = resolve(p); if (!w.ok) return io_error(ENODEV);
    if (w.app || w.system) return io_error(w.app ? EACCES : EROFS);
    return ::mkdir(w.host.c_str(), 0755) ? host_error(errno) : 0;
}
u32 Vfs::remove(const std::string& p, bool dir) {
    Where w = resolve(p); if (!w.ok) return io_error(ENODEV);
    if (w.app || w.system) return io_error(w.app ? EACCES : EROFS);
    if (w.rel.empty()) return io_error(EACCES);
    return (dir ? ::rmdir(w.host.c_str()) : ::unlink(w.host.c_str())) ? host_error(errno) : 0;
}
u32 Vfs::rename(const std::string& a, const std::string& b) {
    Where x = resolve(a), y = resolve(b); if (!x.ok || !y.ok) return io_error(ENODEV);
    if (x.app || y.app || x.system || y.system) return io_error(EACCES);
    return ::rename(x.host.c_str(), y.host.c_str()) ? host_error(errno) : 0;
}
