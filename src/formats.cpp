// SPDX-License-Identifier: GPL-3.0-or-later
#include "formats.h"
#include <fstream>
#include <iterator>
#include <zlib.h>

Bytes read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw Error("can't open " + path);
    return Bytes(std::istreambuf_iterator<char>(f), {});
}
Bytes inflate_bytes(const u8* in, size_t in_size, size_t out_size, bool raw) {
    if (out_size > 0x40000000) throw Error("compressed data is implausibly large");
    Bytes out(out_size + 1); // (never empty: zlib wants somewhere to write)
    z_stream z{};
    if (inflateInit2(&z, raw ? -15 : 15) != Z_OK) throw Error("zlib failed to start");
    z.next_in = const_cast<u8*>(in); z.avail_in = uInt(in_size);
    z.next_out = out.data(); z.avail_out = uInt(out.size());
    int r = inflate(&z, Z_FINISH); size_t got = z.total_out;
    inflateEnd(&z);
    if (r != Z_STREAM_END || got != out_size) throw Error("compressed data is damaged");
    out.resize(out_size);
    return out;
}

Zip::Zip(Bytes data) : d_(std::move(data)) {
    size_t n = d_.size(), e = 0; bool found = false;
    for (size_t back = 22; back <= n && back <= 22 + 65535; back++)
        if (rd<u32>(d_, n - back) == 0x06054b50) { e = n - back; found = true; break; }
    if (!found) throw Error("not a zip/VPK file");
    u32 count = rd<u16>(d_, e + 10); size_t p = rd<u32>(d_, e + 16);
    for (u32 i = 0; i < count; i++) {
        if (rd<u32>(d_, p) != 0x02014b50) throw Error("zip directory is damaged");
        Entry x{rd<u16>(d_, p + 10), rd<u32>(d_, p + 20), rd<u32>(d_, p + 24), rd<u32>(d_, p + 42)};
        u32 nl = rd<u16>(d_, p + 28), el = rd<u16>(d_, p + 30), cl = rd<u16>(d_, p + 32);
        if (p + 46 + nl > n) throw Error("zip directory is damaged");
        entries_[std::string((const char*)&d_[p + 46], nl)] = x;
        p += 46 + nl + el + cl;
    }
}
Bytes Zip::read(const std::string& name) const {
    auto it = entries_.find(name);
    if (it == entries_.end()) throw Error(name + " isn't in the package");
    const Entry& x = it->second;
    if (rd<u32>(d_, x.header) != 0x04034b50) throw Error("zip entry is damaged");
    size_t at = size_t(x.header) + 30 + rd<u16>(d_, x.header + 26) + rd<u16>(d_, x.header + 28);
    if (at > d_.size() || d_.size() - at < x.csize) throw Error("zip entry is truncated");
    if (x.method == 8) return inflate_bytes(&d_[at], x.csize, x.usize, true);
    if (x.method != 0 || x.csize != x.usize) throw Error("zip entry uses an unsupported method");
    return Bytes(d_.begin() + at, d_.begin() + at + x.csize);
}

std::map<std::string, std::string> parse_sfo(const Bytes& d) {
    std::map<std::string, std::string> out;
    if (rd<u32>(d, 0) != 0x46535000) throw Error("not a PARAM.SFO");
    u32 keys = rd<u32>(d, 8), data = rd<u32>(d, 12), n = rd<u32>(d, 16);
    for (u32 i = 0; i < n; i++) {
        size_t e = 20 + size_t(i) * 16;
        u16 ko = rd<u16>(d, e), type = rd<u16>(d, e + 2); u32 len = rd<u32>(d, e + 4), off = rd<u32>(d, e + 12);
        std::string k, v;
        for (size_t p = size_t(keys) + ko; char c = char(rd<u8>(d, p)); p++) k += c;
        if (type == 0x0404) v = std::to_string(rd<u32>(d, size_t(data) + off));
        else for (u32 j = 0; j < len; j++) { char c = char(rd<u8>(d, size_t(data) + off + j)); if (!c) break; v += c; }
        out[k] = v;
    }
    return out;
}

Elf parse_executable(const Bytes& d) {
    size_t ehdr = 0, phdr = 0, info = 0; bool self = false;
    if (rd<u32>(d, 0) == 0x00454353) { // "SCE\0"
        self = true;
        ehdr = rd<u64>(d, 0x40); phdr = rd<u64>(d, 0x48); info = rd<u64>(d, 0x58);
    }
    if (rd<u32>(d, ehdr) != 0x464C457F) throw Error("not a Vita executable");
    if (rd<u8>(d, ehdr + 4) != 1 || rd<u16>(d, ehdr + 18) != 40) throw Error("not a 32-bit ARM executable");
    Elf elf; elf.type = rd<u16>(d, ehdr + 16); elf.entry = rd<u32>(d, ehdr + 24);
    if (!self) phdr = rd<u32>(d, ehdr + 28);
    u32 n = rd<u16>(d, ehdr + 44);
    for (u32 i = 0; i < n; i++) {
        size_t p = phdr + size_t(i) * 32;
        ElfSegment s{rd<u32>(d, p), rd<u32>(d, p + 8), rd<u32>(d, p + 20), rd<u32>(d, p + 24), rd<u32>(d, p + 28), {}};
        u64 off = rd<u32>(d, p + 4), len = rd<u32>(d, p + 16), stored = len; bool packed = false;
        if (self) {
            size_t q = info + size_t(i) * 32;
            off = rd<u64>(d, q); stored = rd<u64>(d, q + 8);
            packed = rd<u64>(d, q + 16) == 2;
            if (rd<u64>(d, q + 24) == 1 && stored)
                throw Error("this executable is encrypted: decrypt it on your own Vita first");
        }
        if (stored && (off > d.size() || stored > d.size() - off)) throw Error("executable is truncated"); // (an empty part can be said to be anywhere, even past the end)
        if (!stored && !len) {} // nothing in the file for this one
        else if (packed) s.data = inflate_bytes(&d[off], stored, len, false);
        else if (stored < len) throw Error("executable is truncated");
        else s.data.assign(d.begin() + off, d.begin() + off + len);
        if (s.type == Elf::LOAD && s.memsz < s.data.size()) throw Error("segment sizes are inconsistent");
        elf.segments.push_back(std::move(s));
    }
    return elf;
}
