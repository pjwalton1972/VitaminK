// SPDX-License-Identifier: GPL-3.0-or-later
#include "hle.h"
#include <algorithm>
#include <cerrno>
#include <ctime>

struct Dir { std::vector<FileInfo> items; size_t at = 0; };
struct IoState { std::map<u32, std::shared_ptr<Vfs::File>> files; std::map<u32, Dir> dirs; };
static IoState& io() { static IoState s; return s; }
static const u32 BADFD = io_error(EBADF);

static std::shared_ptr<Vfs::File> file(u32 fd) {
    auto& f = io().files;
    if (fd < 3 && !f.count(fd)) { auto t = std::make_shared<Vfs::File>(); t->tty = true; t->writable = true; f[fd] = t; }
    auto it = f.find(fd); return it == f.end() ? nullptr : it->second;
}
static u64 file_size(Vfs::File& f) {
    if (!f.f) return f.bytes.size();
    fseeko(f.f, 0, SEEK_END); return u64(ftello(f.f));
}
static void put_time(Env& e, u32 p, i64 t) {
    time_t s = t; tm m{}; gmtime_r(&s, &m);
    u16 v[6] = {u16(m.tm_year + 1900), u16(m.tm_mon + 1), u16(m.tm_mday), u16(m.tm_hour), u16(m.tm_min), u16(m.tm_sec)};
    std::memcpy(e.mem.host(p, 12), v, 12); e.mem.write<u32>(p + 12, 0);
}
static void put_stat(Env& e, u32 p, const FileInfo& i) {
    std::memset(e.mem.host(p, 0x58), 0, 0x58);
    e.mem.write<u32>(p, (i.dir ? 0010000 : 0020000) | (i.fixed ? 0404 : 0606)); e.mem.write<u64>(p + 8, i.size);
    for (u32 k = 0; k < 3; k++) put_time(e, p + 0x10 + k * 0x10, i.mtime);
}
static u32 open(Env& e, Str path, u32 flags, u32) {
    std::shared_ptr<Vfs::File> f; std::string p = path.get(e);
    u32 r = e.vfs.open(p, flags, f);
    logf(Log::Info, "open %s -> %08x", p.c_str(), r);
    if (r) return r;
    u32 id = e.kernel.new_uid(); io().files[id] = f; return id;
}
static u32 read(Env& e, u32 fd, u32 buf, u32 n) {
    auto f = file(fd); if (!f) return BADFD;
    if (!f->readable) return io_error(EACCES);
    if (f->tty || !n) return 0;
    u8* d = e.mem.host(buf, n);
    if (f->f) { fseeko(f->f, off_t(f->pos), SEEK_SET); n = u32(fread(d, 1, n, f->f)); }
    else { n = u32(std::min<u64>(n, f->bytes.size() - std::min<u64>(f->pos, f->bytes.size()))); if (n) std::memcpy(d, &f->bytes[f->pos], n); }
    f->pos += n; return n;
}
static u32 write(Env& e, u32 fd, u32 buf, u32 n) {
    auto f = file(fd); if (!f) return BADFD;
    if (!f->writable) return io_error(EACCES);
    if (!n) return 0;
    const u8* s = e.mem.host(buf, n);
    if (f->tty) { e.print(std::string((const char*)s, n)); return n; }
    if (f->append) f->pos = file_size(*f);
    fseeko(f->f, off_t(f->pos), SEEK_SET);
    size_t w = fwrite(s, 1, n, f->f); fflush(f->f);
    f->pos += w; return w ? u32(w) : io_error(ENOSPC);
}
static i64 seek(Env&, u32 fd, i64 off, u32 whence) {
    auto f = file(fd); if (!f) return i32(BADFD);
    if (f->tty) return i32(io_error(ESPIPE));
    if (whence > 2) return i32(io_error(EINVAL));
    i64 to = off + (whence == 1 ? i64(f->pos) : whence == 2 ? i64(file_size(*f)) : 0);
    if (to < 0) return i32(io_error(EINVAL));
    f->pos = u64(to); return to;
}
static u32 dread(Env& e, u32 fd, u32 p) {
    auto it = io().dirs.find(fd); if (it == io().dirs.end()) return BADFD;
    Dir& d = it->second; if (d.at >= d.items.size()) return 0;
    const FileInfo& i = d.items[d.at++];
    std::memset(e.mem.host(p, 0x160), 0, 0x160); put_stat(e, p, i);
    std::string n = i.name.substr(0, 255); std::memcpy(e.mem.host(p + 0x58, 256), n.c_str(), n.size() + 1);
    return 1;
}

void register_io(Hle& h) {
    const char *L = "SceLibKernel", *I = "SceIofilemgr";
    io() = {};
    h.add(L, "sceIoOpen", open);
    h.add(I, "sceIoRead", read); h.add(I, "sceIoWrite", write);
    h.add(L, "sceIoLseek", +[](Env& e, u32 fd, i64 off, u32 wh) { return seek(e, fd, off, wh); });
    h.add(I, "sceIoLseek32", +[](Env& e, u32 fd, i32 off, u32 wh) { return i32(seek(e, fd, off, wh)); });
    h.add(L, "sceIoPread", +[](Env& e, u32 fd, u32 buf, u32 n, u64 at) -> u32 { auto f = file(fd); if (!f) return BADFD; u64 was = f->pos; f->pos = at; u32 r = read(e, fd, buf, n); f->pos = was; return r; });
    h.add(L, "sceIoPwrite", +[](Env& e, u32 fd, u32 buf, u32 n, u64 at) -> u32 { auto f = file(fd); if (!f) return BADFD; u64 was = f->pos; f->pos = at; u32 r = write(e, fd, buf, n); f->pos = was; return r; });
    h.add(I, "sceIoClose", +[](Env&, u32 fd) { return io().files.erase(fd) ? 0u : BADFD; });
    h.add(I, "sceIoSyncByFd", +[](Env&, u32 fd, u32) { return file(fd) ? 0u : BADFD; });
    h.add(L, "sceIoSync", +[](Env&, u32, u32) { return 0u; });
    h.add(L, "sceIoIoctl", +[](Env&, u32 fd, u32 command) { // 0x1001 comes from libpvf, which ignores the answer: how much of a font to read ahead
        if (!file(fd)) return BADFD;
        if (command != 0x1001) { logf(Log::Warn, "sceIoIoctl: command %x isn't known", command); return io_error(EINVAL); }
        return 0u;
    });
    h.add(L, "sceIoGetstat", +[](Env& e, Str p, u32 out) { FileInfo i; u32 r = e.vfs.stat(p.get(e), i); if (!r) put_stat(e, out, i); return r; });
    h.add(L, "sceIoGetstatByFd", +[](Env& e, u32 fd, u32 out) {
        auto f = file(fd); if (!f) return BADFD;
        FileInfo i = f->info; i.size = f->tty ? 0 : file_size(*f); put_stat(e, out, i); return 0u; });
    h.add(L, "sceIoDopen", +[](Env& e, Str p) -> u32 {
        Dir d; if (u32 r = e.vfs.list(p.get(e), d.items)) return r;
        u32 id = e.kernel.new_uid(); io().dirs[id] = std::move(d); return id; });
    h.add(L, "sceIoDread", dread);
    h.add(I, "sceIoDclose", +[](Env&, u32 fd) { return io().dirs.erase(fd) ? 0u : BADFD; });
    h.add(L, "sceIoDevctl", +[](Env& e, Str, u32 cmd, u32, u32, u32 out, u32 n) -> u32 {
        if (cmd != 0x3001 || !out || n < 24) return 0x80010013;
        std::error_code x; auto s = std::filesystem::space(e.vfs.data.empty() ? "." : e.vfs.data, x); if (x) return io_error(5); // the size of the card, and what's free
        e.mem.write<u64>(out, s.capacity); e.mem.write<u64>(out + 8, s.available); e.mem.write<u32>(out + 16, 0x8000); e.mem.write<u32>(out + 20, 0); return 0; });
    h.add(L, "sceIoMkdir", +[](Env& e, Str p, u32) { return e.vfs.mkdir(p.get(e)); });
    h.add(L, "sceIoRmdir", +[](Env& e, Str p) { return e.vfs.remove(p.get(e), true); });
    h.add(L, "sceIoRemove", +[](Env& e, Str p) { return e.vfs.remove(p.get(e), false); });
    h.add(L, "sceIoRename", +[](Env& e, Str a, Str b) { return e.vfs.rename(a.get(e), b.get(e)); });
    h.add(L, "sceIoChstat", +[](Env& e, Str p, u32, u32) { FileInfo i; return e.vfs.stat(p.get(e), i); });
    h.add(L, "sceIoChstatByFd", +[](Env&, u32 fd, u32, u32) { return file(fd) ? 0u : BADFD; });
}
