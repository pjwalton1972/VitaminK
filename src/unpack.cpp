// SPDX-License-Identifier: GPL-3.0-or-later
#include "unpack.h"
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <zlib.h>
extern "C" {
#include "7z.h"
#include "7zAlloc.h"
#include "7zCrc.h"
#include "Lzma2Dec.h"
}
namespace fs = std::filesystem;

namespace {
constexpr size_t PIECE = 1 << 20;
std::string lower(std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c = char(c + 32); return s; }
bool ends(const std::string& s, const char* e) { size_t n = std::strlen(e); return s.size() >= n && !s.compare(s.size() - n, n, e); }

// A file, or one that's been cut into .001, .002 and so on
class Parts {
public:
    explicit Parts(const std::string& path) {
        add(path); if (!ends(path, ".001")) return;
        std::error_code e; u64 first = parts_[0].size;
        for (int i = 2; i < 1000; i++) {
            std::string p = path.substr(0, path.size() - 3) + fmt("%03d", i); if (!fs::exists(p, e)) break;
            if (parts_.back().size != first) throw Error(fmt("part %d of the archive is shorter than it should be. Did it finish copying?", i - 1));
            add(p);
        }
    }
    u64 size() const { return size_; } size_t count() const { return parts_.size(); }
    void read(u64 at, void* to, size_t n) { // all of it, or it throws
        u8* o = static_cast<u8*>(to);
        for (auto& p : parts_) {
            if (at >= p.size) { at -= p.size; continue; }
            if (!n) return;
            size_t k = size_t(std::min<u64>(n, p.size - at)); if (fseeko(p.f.get(), off_t(at), SEEK_SET) || fread(o, 1, k, p.f.get()) != k) throw Error("the archive couldn't be read");
            o += k; n -= k; at = 0;
        }
        if (n) throw Error(parts_.size() > 1 ? "some of the archive's parts are missing" : "the archive isn't all there");
    }
private:
    struct Part { std::unique_ptr<FILE, int (*)(FILE*)> f; u64 size; };
    void add(const std::string& p) { std::error_code e; Part x{{fopen(p.c_str(), "rb"), fclose}, fs::file_size(p, e)}; if (!x.f || e) throw Error("the archive can't be opened"); size_ += x.size; parts_.push_back(std::move(x)); }
    std::vector<Part> parts_; u64 size_ = 0;
};

class ZipFile final : public Archive {
public:
    explicit ZipFile(const std::string& path) : in_(path) {
        const size_t n = size_t(std::min<u64>(in_.size(), 65557)); if (n < 22) throw Error("it isn't a zip archive");
        Bytes b(n); in_.read(in_.size() - n, b.data(), n); size_t at = n - 22; while (at && rd<u32>(b, at) != 0x06054B50) at--;
        if (rd<u32>(b, at) != 0x06054B50) throw Error("the zip archive isn't all there. Did it finish copying?");
        u64 count = rd<u16>(b, at + 10), size = rd<u32>(b, at + 12), dir = rd<u32>(b, at + 16);
        if ((count == 0xFFFF || dir == 0xFFFFFFFF || size == 0xFFFFFFFF) && at >= 20 && rd<u32>(b, at - 20) == 0x07064B50) { Bytes z(56); in_.read(rd<u64>(b, at - 12), z.data(), 56); if (rd<u32>(z, 0) == 0x06064B50) { count = rd<u64>(z, 32); size = rd<u64>(z, 40); dir = rd<u64>(z, 48); } }
        if (size > (256u << 20) || dir + size > in_.size()) throw Error("the zip archive is damaged");
        Bytes d(static_cast<size_t>(size)); in_.read(dir, d.data(), d.size());
        for (size_t p = 0; count-- && p + 46 <= d.size();) {
            if (rd<u32>(d, p) != 0x02014B50) throw Error("the zip archive is damaged");
            Item i{rd<u32>(d, p + 20), rd<u32>(d, p + 42), rd<u32>(d, p + 16), rd<u16>(d, p + 10), rd<u16>(d, p + 8)}; u64 whole = rd<u32>(d, p + 24); const u32 nn = rd<u16>(d, p + 28), xn = rd<u16>(d, p + 30), cn = rd<u16>(d, p + 32);
            if (p + 46 + nn + xn > d.size()) throw Error("the zip archive is damaged");
            std::string name(d.begin() + long(p + 46), d.begin() + long(p + 46 + nn)); size_t x = p + 46 + nn, end = x + xn;
            while (x + 4 <= end) { u32 id = rd<u16>(d, x), k = rd<u16>(d, x + 2); size_t q = x + 4, stop = std::min(end, q + k); if (id == 1) for (u64* v : {&whole, &i.packed, &i.at}) if (*v == 0xFFFFFFFF && q + 8 <= stop) { *v = rd<u64>(d, q); q += 8; } x += 4 + k; }
            p += 46 + nn + xn + cn; if (name.empty() || name.back() == '/') continue;
            items_.push_back(i); files_.push_back({name, whole});
        }
    }
    void unpack(const To& to) override {
        Bytes in(PIECE), out(PIECE);
        for (size_t n = 0; n < items_.size(); n++) {
            const Item& i = items_[n]; if (!to.begin(n)) continue;
            if (i.flags & 1) throw Error("the archive has a password on it, so make one without");
            if (i.method && i.method != 8) throw Error("the zip archive is packed in a way that VitaminK can't read. An ordinary zip or a .7z will do");
            Bytes h(30); in_.read(i.at, h.data(), 30); if (rd<u32>(h, 0) != 0x04034B50) throw Error("the zip archive is damaged");
            u64 at = i.at + 30 + rd<u16>(h, 26) + rd<u16>(h, 28), left = i.packed, made = 0; uLong crc = 0; auto give = [&](const u8* p, size_t k) { made += k; if (made > files_[n].size) throw Error("the zip archive is damaged"); crc = crc32(crc, p, uInt(k)); to.data(p, k); };
            if (!i.method) while (left) { size_t k = size_t(std::min<u64>(left, PIECE)); in_.read(at, in.data(), k); give(in.data(), k); at += k; left -= k; }
            else {
                z_stream z{}; if (inflateInit2(&z, -15) != Z_OK) throw Error("out of memory"); std::unique_ptr<z_stream, int (*)(z_stream*)> close(&z, inflateEnd); int r = Z_OK;
                while (r != Z_STREAM_END) {
                    if (!z.avail_in && left) { size_t k = size_t(std::min<u64>(left, PIECE)); in_.read(at, in.data(), k); at += k; left -= k; z.next_in = in.data(); z.avail_in = uInt(k); }
                    z.next_out = out.data(); z.avail_out = uInt(PIECE); r = inflate(&z, Z_NO_FLUSH); if (r != Z_OK && r != Z_STREAM_END) throw Error("the zip archive is damaged"); give(out.data(), PIECE - z.avail_out);
                }
            }
            if (made != files_[n].size || crc != i.crc) throw Error("the zip archive is damaged: " + files_[n].name + " doesn't come out right");
            to.end();
        }
    }
private:
    struct Item { u64 packed, at; u32 crc; u16 method, flags; };
    Parts in_; std::vector<Item> items_;
};

// 7z, with the LZMA SDK. It would unpack each run of files into memory whole; the usual kinds are done here a piece at a time instead.
class SevenZip final : public Archive {
public:
    explicit SevenZip(const std::string& path) : in_(path) {
        static std::once_flag once; std::call_once(once, CrcGenerateTable);
        seek_.v.Read = [](ISeekInStreamPtr p, void* buf, size_t* n) -> SRes { auto* s = reinterpret_cast<const Seek*>(p); auto& me = *s->me; *n = size_t(std::min<u64>(*n, me.in_.size() - std::min(me.at_, me.in_.size()))); try { me.in_.read(me.at_, buf, *n); } catch (const std::exception&) { return SZ_ERROR_READ; } me.at_ += *n; return SZ_OK; };
        seek_.v.Seek = [](ISeekInStreamPtr p, Int64* pos, ESzSeek how) -> SRes { auto& me = *reinterpret_cast<const Seek*>(p)->me; me.at_ = u64(*pos + (how == SZ_SEEK_CUR ? Int64(me.at_) : how == SZ_SEEK_END ? Int64(me.in_.size()) : 0)); *pos = Int64(me.at_); return SZ_OK; };
        seek_.me = this; room_.resize(1 << 18); LookToRead2_CreateVTable(&look_, False); look_.buf = room_.data(); look_.bufSize = room_.size(); look_.realStream = &seek_.v; LookToRead2_INIT(&look_)
        SzArEx_Init(&db_); SRes r = SzArEx_Open(&db_, &look_.vt, &alloc_, &alloc_);
        if (r != SZ_OK) { SzArEx_Free(&db_, &alloc_); throw Error(r == SZ_ERROR_NO_ARCHIVE ? "it isn't a .7z archive" : r == SZ_ERROR_UNSUPPORTED ? "the .7z archive is packed in a way that VitaminK can't read, or has a password on it" : in_.count() > 1 ? "the archive's parts aren't all there. They all need to be in one folder" : "the .7z archive isn't all there, or it's damaged"); }
        for (UInt32 i = 0; i < db_.NumFiles; i++) {
            if (SzArEx_IsDir(&db_, i)) continue;
            size_t n = SzArEx_GetFileNameUtf16(&db_, i, nullptr); std::vector<UInt16> w(n); SzArEx_GetFileNameUtf16(&db_, i, w.data()); std::string s;
            for (size_t k = 0; k + 1 < n; k++) { u32 c = w[k]; if (c >= 0xD800 && c < 0xDC00 && k + 2 < n) c = 0x10000 + ((c & 1023) << 10) + (w[++k] & 1023); if (c < 128) s += char(c); else if (c < 0x800) { s += char(0xC0 | c >> 6); s += char(0x80 | (c & 63)); } else { if (c < 0x10000) s += char(0xE0 | c >> 12); else { s += char(0xF0 | c >> 18); s += char(0x80 | (c >> 12 & 63)); } s += char(0x80 | (c >> 6 & 63)); s += char(0x80 | (c & 63)); } }
            number_.push_back(i); files_.push_back({s, SzArEx_GetFileSize(&db_, i)});
        }
    }
    ~SevenZip() override { SzArEx_Free(&db_, &alloc_); }
    void unpack(const To& to) override {
        const CSzAr& ar = db_.db; std::vector<std::vector<size_t>> in(ar.NumFolders);
        for (size_t n = 0; n < number_.size(); n++) { const UInt32 folder = db_.FileToFolder[number_[n]]; if (folder < ar.NumFolders) in[folder].push_back(n); else if (to.begin(n)) to.end(); } // (those in none are empty)
        for (UInt32 k = 0; k < ar.NumFolders; k++) if (!in[k].empty()) { Files f{this, &to, in[k]}; stream(ar, k, f); if (f.i < in[k].size()) throw Error("the .7z archive isn't all there"); }
    }
private:
    struct Seek { ISeekInStream v; SevenZip* me; };
    // Cuts one long run of bytes into the files that it holds
    struct Files {
        SevenZip* me; const To* to; const std::vector<size_t>& list; size_t i = 0; u64 made = 0; bool open = false, wanted = false; UInt32 crc = 0;
        void take(const u8* p, size_t k) {
            while (i < list.size() && (k || !open)) {
                const size_t n = list[i];
                if (!open) { wanted = to->begin(n); open = true; made = 0; crc = CRC_INIT_VAL; }
                size_t c = size_t(std::min<u64>(k, me->files_[n].size - made)); crc = CrcUpdate(crc, p, c); if (wanted && c) to->data(p, c); made += c; p += c; k -= c;
                if (made < me->files_[n].size) return;
                const UInt32 q = me->number_[n]; if (SzBitWithVals_Check(&me->db_.CRCs, q) && CRC_GET_DIGEST(crc) != me->db_.CRCs.Vals[q]) throw Error("the .7z archive is damaged: " + me->files_[n].name + " doesn't come out right");
                if (wanted) to->end();
                open = false; i++;
            }
        }
    };
    void stream(const CSzAr& ar, UInt32 folder, Files& f) {
        CSzFolder c; CSzData sd; sd.Data = ar.CodersData + ar.FoCodersOffsets[folder]; sd.Size = ar.FoCodersOffsets[folder + 1] - ar.FoCodersOffsets[folder]; if (SzGetNextFolderItem(&c, &sd) != SZ_OK) throw Error("the .7z archive is damaged");
        const UInt32 pack = ar.FoStartPackStreamIndex[folder]; u64 at = db_.dataPos + ar.PackPositions[pack], left = ar.PackPositions[pack + 1] - ar.PackPositions[pack], whole = SzAr_GetFolderUnpackSize(&ar, folder);
        const UInt32 how = c.NumCoders == 1 ? c.Coders[0].MethodID : ~0u; const u8* props = ar.CodersData + ar.FoCodersOffsets[folder] + (c.NumCoders ? c.Coders[0].PropsOffset : 0); Bytes in(PIECE);
        if (how == 0) { while (left) { size_t k = size_t(std::min<u64>(left, PIECE)); in_.read(at, in.data(), k); f.take(in.data(), k); at += k; left -= k; } return; }
        if (how == 0x21 || how == 0x30101) { // LZMA2, LZMA: into their own window, and out of it as it fills
            const bool two = how == 0x21; CLzma2Dec d2; CLzmaDec d1; Lzma2Dec_CONSTRUCT(&d2) LzmaDec_CONSTRUCT(&d1)
            if ((two ? Lzma2Dec_Allocate(&d2, props[0], &alloc_) : LzmaDec_Allocate(&d1, props, c.Coders[0].PropsSize, &alloc_)) != SZ_OK) throw Error("there isn't the memory to unpack this archive");
            struct Close { bool two; CLzma2Dec* b; CLzmaDec* a; const ISzAlloc* m; ~Close() { if (two) Lzma2Dec_Free(b, m); else LzmaDec_Free(a, m); } } close{two, &d2, &d1, &alloc_};
            CLzmaDec& d = two ? d2.decoder : d1; if (two) Lzma2Dec_Init(&d2); else LzmaDec_Init(&d1);
            u64 made = 0; size_t have = 0, used = 0;
            while (made < whole) {
                if (used == have && left) { have = size_t(std::min<u64>(left, PIECE)); in_.read(at, in.data(), have); at += have; left -= have; used = 0; }
                if (d.dicPos == d.dicBufSize) d.dicPos = 0;
                const SizeT from = d.dicPos, room = SizeT(std::min<u64>(d.dicBufSize - from, std::min<u64>(whole - made, PIECE * 4))); SizeT k = have - used; ELzmaStatus st;
                SRes r = two ? Lzma2Dec_DecodeToDic(&d2, from + room, in.data() + used, &k, LZMA_FINISH_ANY, &st) : LzmaDec_DecodeToDic(&d1, from + room, in.data() + used, &k, LZMA_FINISH_ANY, &st);
                used += k; const SizeT got = d.dicPos - from; if (r != SZ_OK || (!got && !k)) throw Error("the .7z archive is damaged");
                f.take(d.dic + from, got); made += got;
            }
            return;
        }
        if (whole > (512u << 20)) throw Error("the .7z archive is packed in a way that needs too much memory here. An ordinary zip will do");
        Bytes out(static_cast<size_t>(whole)); if (LookInStream_SeekTo(&look_.vt, db_.dataPos) != SZ_OK || SzAr_DecodeFolder(&ar, folder, &look_.vt, db_.dataPos, out.data(), out.size(), &alloc_) != SZ_OK) throw Error("the .7z archive is damaged, or packed in a way that VitaminK can't read");
        for (size_t i = 0; i < out.size(); i += PIECE) f.take(&out[i], std::min(PIECE, out.size() - i));
    }
    Parts in_; Seek seek_{}; u64 at_ = 0; CLookToRead2 look_{}; Bytes room_; CSzArEx db_; ISzAlloc alloc_{SzAlloc, SzFree}; std::vector<UInt32> number_;
};
}
bool looks_packed(const std::string& name) { std::string n = lower(name); if (ends(n, ".001")) n.resize(n.size() - 4); return ends(n, ".zip") || ends(n, ".vpk") || ends(n, ".7z") || ends(n, "_7z") || ends(n, "_zip"); }
std::unique_ptr<Archive> open_archive(const std::string& path) {
    u8 h[6]{}; if (FILE* f = fopen(path.c_str(), "rb")) { size_t n = fread(h, 1, 6, f); (void)n; fclose(f); } else throw Error("the archive can't be opened");
    if (!std::memcmp(h, "7z\xBC\xAF\x27\x1C", 6)) return std::make_unique<SevenZip>(path);
    if (h[0] == 'P' && h[1] == 'K') return std::make_unique<ZipFile>(path);
    if (!std::memcmp(h, "Rar!", 4)) throw Error("it's a .rar archive, which VitaminK can't read. A .zip or .7z will do");
    throw Error("it isn't a .zip or .7z archive, or it's damaged");
}
