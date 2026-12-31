// SPDX-License-Identifier: GPL-3.0-or-later
// SceJpegEnc and SceJpeg: photographs, written and read. The calls are described in vita-headers; the order of the decoder's arguments, and that a
// quarter-size picture is asked for with 0x20, were read from a game that keeps an album.
#include "../jpeg.h"
#include "hle.h"
#include <cstring>

namespace {
enum : u32 { ENC_SIZE = 0x80650200, ENC_ROOM = 0x80650201, ENC_RATIO = 0x80650202, ENC_FORMAT = 0x80650203, ENC_HEADER = 0x80650204, ENC_POINTER = 0x80650205, BAD_JPEG = 0x80650004, NO_ROOM = 0x80650010 };
struct Writer { u32 width, height, format, out, room, ratio, shown_width, shown_height; }; // at the start of the context that the program gives us
constexpr u32 CONTEXT = 0x400;
Writer writer(Env& e, u32 c) { Writer w; std::memcpy(&w, e.mem.host(c, sizeof w), sizeof w); return w; }
void keep(Env& e, u32 c, const Writer& w) { std::memcpy(e.mem.host(c, sizeof w), &w, sizeof w); }
u32 begin(Env& e, u32 c, u32 width, u32 height, u32 format, u32 out, u32 room) {
    if (!c || !out) return ENC_POINTER;
    if (!width || !height || width > 4096 || height > 4096 || width & 15 || height & 7) return ENC_SIZE;
    if ((format & ~16u) != 8 && (format & ~16u) != 9) return ENC_FORMAT;
    keep(e, c, {width, height, format, out, room, 64, width, height}); return 0;
}
// What passes between converting colours and writing: the three parts, one after another
u32 bytes(const Writer& w) { return w.width * w.height * ((w.format & 15) == 8 ? 3 : 4) / 2; }
u32 convert(Env& e, u32 c, u32 out, u32 in, u32 pitch, u32 kind) {
    if (!c || !out || !in) return ENC_POINTER;
    const Writer w = writer(e, c); if (pitch < w.width) return ENC_SIZE;
    const jpeg::Planes p = jpeg::from_rgba(e.mem.host(in, pitch * w.height * 4), pitch, w.width, w.height, kind == 0, 2, (w.format & 15) == 8 ? 2 : 1);
    u8* o = e.mem.host(out, bytes(w)); for (const auto& q : p.p) { std::memcpy(o, q.data(), q.size()); o += q.size(); } return 0;
}
u32 encode(Env& e, u32 c, u32 in) {
    if (!c || !in) return ENC_POINTER;
    const Writer w = writer(e, c); jpeg::Planes p; p.width = w.width; p.height = w.height; p.h = 2; p.v = (w.format & 15) == 8 ? 2 : 1; const u8* from = e.mem.host(in, bytes(w));
    for (int i = 0; i < 3; i++) { const size_t n = size_t(p.stride(i)) * p.rows(i); p.p[i].assign(from, from + n); from += n; }
    if (w.shown_width < w.width || w.shown_height < w.height) { // only part of it is wanted
        jpeg::Planes q; q.width = w.shown_width; q.height = w.shown_height; q.h = p.h; q.v = p.v; for (int i = 0; i < 3; i++) { q.p[i].resize(size_t(q.stride(i)) * q.rows(i)); for (u32 y = 0; y < q.rows(i); y++) std::memcpy(&q.p[i][size_t(y) * q.stride(i)], &p.p[i][size_t(y) * p.stride(i)], q.stride(i)); }
        p = std::move(q);
    }
    const Bytes b = jpeg::write(p, int(w.ratio)); if (b.size() > w.room) return ENC_ROOM;
    std::memcpy(e.mem.host(w.out, u32(b.size())), b.data(), b.size()); logf(Log::Info, "a photograph: %u x %u, %zu bytes", p.width, p.height, b.size()); return u32(b.size());
}
// 0x10, 0x20 and 0x40 ask for it at a half, a quarter or an eighth of the size. Gives the width and height.
u32 decode(Env& e, u32 from, u32 n, u32 to, u32 room, u32 mode, bool colours) {
    if (!from || !to || !n) return BAD_JPEG;
    try {
        const jpeg::Planes p = jpeg::smaller(jpeg::read(e.mem.host(from, n), n), mode & 0x40 ? 3 : mode & 0x20 ? 2 : mode & 0x10 ? 1 : 0); size_t need = size_t(p.width) * p.height * 4;
        if (!colours) { need = 0; for (int i = 0; i < (p.grey ? 1 : 3); i++) need += p.p[i].size(); }
        if (need > room) return NO_ROOM;
        u8* o = e.mem.host(to, u32(need)); if (colours) jpeg::to_rgba(p, o, p.width); else for (int i = 0; i < (p.grey ? 1 : 3); i++) { std::memcpy(o, p.p[i].data(), p.p[i].size()); o += p.p[i].size(); }
        return p.width << 16 | p.height;
    } catch (const std::exception& x) { e.problem(std::string("a picture couldn't be read: ") + x.what()); return BAD_JPEG; }
}
}

void register_pictures(Hle& h) {
    const char* W = "SceJpegEncUser";
    h.add(W, "sceJpegEncoderGetContextSize", +[](Env&) { return CONTEXT; });
    h.add(W, "sceJpegEncoderInit", +[](Env& e, u32 c, u32 width, u32 height, u32 format, u32 out, u32 room) { return begin(e, c, width, height, format, out, room); });
    h.add(W, "sceJpegEncoderInitWithParam", +[](Env& e, u32 c, Ptr<u32> p) { return p ? begin(e, c, p.read(e, 1), p.read(e, 2), p.read(e, 3), p.read(e, 4), p.read(e, 5)) : u32(ENC_POINTER); });
    h.add(W, "sceJpegEncoderEnd", +[](Env&, u32 c) { return c ? 0u : u32(ENC_POINTER); });
    h.add(W, "sceJpegEncoderSetCompressionRatio", +[](Env& e, u32 c, u32 r) -> u32 { if (!c) return ENC_POINTER; if (r > 255) return ENC_RATIO; Writer w = writer(e, c); w.ratio = r; keep(e, c, w); return 0; });
    h.add(W, "sceJpegEncoderSetOutputAddr", +[](Env& e, u32 c, u32 out, u32 room) -> u32 { if (!c || !out) return ENC_POINTER; Writer w = writer(e, c); w.out = out; w.room = room; keep(e, c, w); return 0; });
    h.add(W, "sceJpegEncoderSetValidRegion", +[](Env& e, u32 c, u32 width, u32 height) -> u32 { if (!c) return ENC_POINTER; Writer w = writer(e, c); if (!width || !height || width > w.width || height > w.height) return ENC_SIZE; w.shown_width = width; w.shown_height = height; keep(e, c, w); return 0; });
    h.add(W, "sceJpegEncoderSetHeaderMode", +[](Env&, u32 c, u32 m) -> u32 { return !c ? u32(ENC_POINTER) : m > 1 ? u32(ENC_HEADER) : 0u; }); // (we always write a whole JPEG, which is a moving one's picture as well)
    h.add(W, "sceJpegEncoderCsc", convert); h.add(W, "sceJpegEncoderEncode", encode);

    const char* R = "SceJpegUser";
    h.add(R, "sceJpegInitMJpeg sceJpegInitMJpegWithParam sceJpegFinishMJpeg", +[](Env&) { return 0u; });
    h.add(R, "sceJpegDecodeMJpeg", +[](Env& e, u32 from, u32 n, u32 to, u32 room, u32 mode) { return decode(e, from, n, to, room, mode, true); });
    h.add(R, "sceJpegDecodeMJpegYCbCr", +[](Env& e, u32 from, u32 n, u32 to, u32 room, u32 mode) { return decode(e, from, n, to, room, mode, false); });
}
