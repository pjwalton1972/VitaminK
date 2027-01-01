// SPDX-License-Identifier: GPL-3.0-or-later
// SceAtrac: plays ATRAC9 files (a RIFF, like a .wav) from a buffer that the program keeps topping up. It works out what has to be
// read next, so that a tune can go round between two points for ever, and the program only does as it's told.
#include "hle.h"
extern "C" {
#include <libatrac9.h>
}
#include <algorithm>
#include <cstring>

namespace {
constexpr u32 BAD_POINTER = 0x80630000, BAD_TYPE = 0x80630003, NOT_CREATED = 0x80630007, TOO_MANY = 0x80630008, UNSUPPORTED = 0x80630009, BAD_DATA = 0x8063000A, TOO_LITTLE = 0x8063000B, BAD_HANDLE = 0x8063000C, OVER_BUFFER = 0x8063000D,
    SHORTAGE = 0x80630010, ALL_DECODED = 0x80630011, BAD_OUTPUT = 0x80630012, TOO_MUCH = 0x80630013, BAD_SAMPLE = 0x80630015, NO_SUB = 0x80630016, BAD_LOOPS = 0x80630030, BROKEN = 0x807F0000;
struct Tune {
    u32 buffer = 0, room = 0;                            // the program's
    u32 data = 0, size = 0, channels = 0, rate = 0, each = 0, samples = 0; // where the sound starts in the file and where it ends; bytes and samples in a block
    i64 delay = 0, end = 0, loop_start = -1, loop_end = -1; // in samples. The coder puts some silence first, which isn't counted
    i32 loops = 0; u32 output = 256; i32 broken = 0;
    void* codec = nullptr; Atrac9CodecInfo info{}; u8 config[4]{};
    bool whole = false;                                  // it all fits, so it's only read once
    u64 written = 0, used = 0; u32 file = 0; i32 loops_to_read = 0;  // how much has come in and been used, going round the buffer; and what's wanted next, by its place in the file
    u32 block = 0; i64 at = 0; i32 loops_left = 0; std::vector<i16> pcm; u32 from = 0; i64 skip_to = 0; bool over = false; // what's played next
    ~Tune() { if (codec) Atrac9ReleaseHandle(codec); }
    bool again() { if (codec) Atrac9ReleaseHandle(codec); codec = Atrac9GetHandle(); return codec && !Atrac9InitDecoder(codec, config) && !Atrac9GetCodecInfo(codec, &info); }
    u32 blocks() const { return (size - data) / each; }
    u32 block_of(i64 sample) const { return std::min(u32((sample + delay) / samples), blocks() - 1); }
    u32 back() const { const u32 b = block_of(loop_start); return b ? b - 1 : 0; } // one early, as each block leans on the one before
    u32 stop() const { return !whole && loop_start >= 0 && loops_to_read ? data + (block_of(loop_end) + 1) * each : size; } // where reading goes back from, or ends
    bool all_in() const { return file >= size; }
    u32 vacant() const { if (all_in()) return 0; return whole ? size - file : u32(room - (written - used)); }
    void took(u32 n) { written += n; file += n; if (!whole && loop_start >= 0 && loops_to_read && file >= stop()) { file = data + back() * each; if (loops_to_read > 0) loops_to_read--; } }
    u32 status() const { return u32(over) | (all_in() ? 2u : 0u); }
};
struct Tunes { bool made = false; i32 next = 1; std::map<i32, std::unique_ptr<Tune>> t; };
Tunes& all(Env& e) { if (!e.atrac) e.atrac = std::make_shared<Tunes>(); return *std::static_pointer_cast<Tunes>(e.atrac); }
Tune* find(Env& e, i32 id) { auto& t = all(e).t; auto it = t.find(id); return it == t.end() ? nullptr : it->second.get(); }
#define TUNE Tune* t = find(e, id); if (!t) return BAD_HANDLE

u32 create(Env& e, u32 type, u32 group, u32 room, u32) { if (type != 0x2003) return BAD_TYPE; if (!group || !room) return BAD_POINTER; Tunes& a = all(e); if (a.made) return 0x80630006; a.made = true; return 0; }
// What's in the buffer so far has to have everything up to where the sound starts.
u32 open(Env& e, u32 buffer, u32 n, u32 room) {
    Tunes& a = all(e); if (!a.made) return NOT_CREATED;
    if (!buffer) return BAD_POINTER;
    if (n > room) return OVER_BUFFER;
    if (n < 12) return TOO_LITTLE;
    if (a.t.size() >= 64) return TOO_MANY;
    const u8* p = e.mem.host(buffer, n); auto word = [&](u32 o) { u32 v = 0; if (o + 4 <= n) std::memcpy(&v, p + o, 4); return v; };
    if (std::memcmp(p, "RIFF", 4) || std::memcmp(p + 8, "WAVE", 4)) return BAD_DATA;
    auto t = std::make_unique<Tune>(); t->buffer = buffer; t->room = room; u32 count = 0;
    for (u32 o = 12;;) {
        if (u64(o) + 8 > n) return TOO_LITTLE;
        const u32 size = word(o + 4); const u8* c = p + o; o += 8;
        if (!std::memcmp(c, "data", 4)) { t->data = o; t->size = o + size; break; }
        if (u64(o) + size > n) return TOO_LITTLE;
        if (!std::memcmp(c, "fmt ", 4)) { if (size < 52 || (word(o) & 0xFFFF) != 0xFFFE || word(o + 24) != 0x47E142D2) return UNSUPPORTED; t->channels = word(o) >> 16; t->rate = word(o + 4); std::memcpy(t->config, p + o + 44, 4); }
        else if (!std::memcmp(c, "fact", 4) && size >= 4) { count = word(o); if (size >= 12) t->delay = word(o + 8); else if (size >= 8) t->delay = word(o + 4); }
        else if (!std::memcmp(c, "smpl", 4) && size >= 60 && word(o + 28)) { t->loop_start = word(o + 44); t->loop_end = word(o + 48); }
        o += size + (size & 1);
    }
    if (!t->channels || !t->again() || t->info.superframeSize <= 0) return UNSUPPORTED;
    t->each = u32(t->info.superframeSize); t->samples = u32(t->info.frameSamples * t->info.framesInSuperframe); t->size = t->data + (t->size - t->data) / t->each * t->each;
    if (t->blocks() == 0) return BAD_DATA;
    t->end = (count ? i64(count) : i64(t->blocks()) * t->samples - t->delay) - 1;
    if (t->loop_start >= 0) { t->loop_start = std::max<i64>(t->loop_start - t->delay, 0); t->loop_end = std::min(t->loop_end - t->delay, t->end); if (t->loop_end <= t->loop_start) t->loop_start = t->loop_end = -1; }
    t->whole = t->size <= room; if (!t->whole && room < t->each * 2) return 0x8063000E;
    t->written = t->file = std::min(n, t->size); t->used = t->data; t->at = -t->delay;
    logf(Log::Info, "tune %d: %u channels at %u, %.1f seconds%s%s", a.next, t->channels, t->rate, double(t->end + 1) / t->rate, t->loop_start >= 0 ? ", going round" : "", t->whole ? "" : ", read as it's played");
    a.t[a.next] = std::move(t); return u32(a.next++);
}
// The next block of sound. 0, or why not.
u32 more(Env& e, Tune& t) {
    Bytes b(t.each); const u32 place = t.data + t.block * t.each;
    if (t.whole) { if (place + t.each > t.written) return SHORTAGE; std::memcpy(b.data(), e.mem.host(t.buffer + place, t.each), t.each); }
    else {
        if (t.used + t.each > t.written) return SHORTAGE;
        const u32 o = u32(t.used % t.room), n = std::min(t.each, t.room - o); std::memcpy(b.data(), e.mem.host(t.buffer + o, n), n); if (n < t.each) std::memcpy(b.data() + n, e.mem.host(t.buffer, t.each - n), t.each - n);
        t.used += t.each;
    }
    t.block++; t.pcm.assign(size_t(t.samples) * t.channels, 0); t.from = 0; u32 o = 0;
    for (int f = 0; f < t.info.framesInSuperframe; f++) { int n = 0; if (const int r = Atrac9Decode(t.codec, b.data() + o, t.pcm.data() + size_t(f) * size_t(t.info.frameSamples) * t.channels, &n)) { t.broken = r; t.again(); return BROKEN; } o += u32(n); }
    return 0;
}
u32 decode(Env& e, i32 id, u32 to, Ptr<u32> count, Ptr<u32> status) {
    TUNE; if (!to || !count || !status) return BAD_POINTER;
    count.write(e, 0); status.write(e, t->status()); if (t->over) return ALL_DECODED;
    u32 done = 0; const u32 ch = t->channels; i16* out = reinterpret_cast<i16*>(e.mem.host(to, t->output * ch * 2));
    while (done < t->output) {
        const bool round = t->loop_start >= 0 && t->loops_left != 0; const i64 last = round ? t->loop_end : t->end;
        if (t->at > last) {
            if (!round) { t->over = true; break; }
            if (t->loops_left > 0) t->loops_left--;
            t->block = t->back(); t->at = i64(t->block) * t->samples - t->delay; t->from = t->samples; // heard from the loop's start: what's before it is passed over
            t->pcm.clear(); t->skip_to = t->loop_start; continue;
        }
        if (t->pcm.empty() || t->from >= t->samples) { if (t->block >= t->blocks()) { t->over = true; break; } if (u32 r = more(e, *t)) { if (r == SHORTAGE && done) break; return r; } }
        if (t->at < t->skip_to) { const u32 n = u32(std::min<i64>(t->skip_to - t->at, t->samples - t->from)); t->from += n; t->at += n; continue; }
        const u32 n = u32(std::min<i64>({i64(t->output - done), i64(t->samples - t->from), last + 1 - t->at})); std::memcpy(out + size_t(done) * ch, t->pcm.data() + size_t(t->from) * ch, size_t(n) * ch * 2); t->from += n; t->at += n; done += n;
    }
    if (t->at > t->end && !(t->loop_start >= 0 && t->loops_left)) t->over = true;
    count.write(e, done); status.write(e, t->status()); return 0;
}
u32 stream(Env& e, i32 id, Ptr<u32> o) {
    TUNE; if (!o) return BAD_POINTER; const u32 place = t->whole ? t->file : u32(t->written % t->room); u32 n = t->vacant(); if (n) n = std::min({n, t->stop() - t->file, t->room - place});
    o.write(e, t->buffer + place, 1); o.write(e, t->file, 2); o.write(e, n, 3); return 0;
}
u32 added(Env& e, i32 id, u32 n) { TUNE; if (!n) return 0; if (n > t->vacant() || n > t->stop() - t->file) return TOO_MUCH; t->took(n); return 0; }
u32 set_loops(Env& e, i32 id, i32 n) {
    TUNE; if (n < -1 || (n && t->loop_start < 0)) return BAD_LOOPS;
    t->loops = t->loops_left = t->loops_to_read = n; if (!t->whole && n && t->file >= t->stop()) { t->written -= t->file - t->stop(); t->file = t->stop(); t->took(0); } return 0; // (what came in from past the loop isn't wanted)
}
u32 content(Env& e, i32 id, Ptr<u32> o) {
    TUNE; if (!o) return BAD_POINTER; const bool l = t->loop_start >= 0; const u32 a = l ? t->block_of(t->loop_start) : 0, b = l ? t->block_of(t->loop_end) : 0;
    const u32 v[] = {0x2003, t->channels, t->rate, u32(t->end), u32(t->loop_start), u32(t->loop_end), u32(u64(t->each) * 8 * t->rate / t->samples), t->each, t->samples, u32(t->info.frameSamples), l ? t->data + a * t->each : 0, l ? (b - a + 1) * t->each : 0};
    for (u32 i = 0; i < 12; i++) o.write(e, v[i], i + 1); return 0;
}
u32 restart(Env& e, i32 id, u32 sample) { // only what's still there can be gone back to
    TUNE; if (i64(sample) > t->end) return BAD_SAMPLE; if (!t->whole) return sample ? BAD_SAMPLE : UNSUPPORTED;
    const u32 b = t->block_of(sample); t->block = b ? b - 1 : 0; t->at = i64(t->block) * t->samples - t->delay; t->skip_to = sample; t->pcm.clear(); t->over = false; t->loops_left = t->loops; return 0;
}
}

void register_atrac(Hle& h) {
    const char* A = "SceAtrac";
    h.add(A, "sceAtracQueryDecoderGroupMemSize", +[](Env&, u32 type, u32 g) -> u32 { return type != 0x2003 ? BAD_TYPE : !g ? BAD_POINTER : 0x3000; }); h.add(A, "sceAtracCreateDecoderGroup", create);
    h.add(A, "sceAtracDeleteDecoderGroup", +[](Env& e, u32, u32) -> u32 { Tunes& a = all(e); if (!a.made) return NOT_CREATED; if (!a.t.empty()) return 0x80630018; a.made = false; return 0; });
    h.add(A, "sceAtracGetDecoderGroupInfo", +[](Env& e, u32, Ptr<u32> made, Ptr<u32> left) -> u32 { for (Ptr<u32> p : {made, left}) if (p) { p.write(e, 1, 1); p.write(e, 16, 2); } return 0; });
    h.add(A, "sceAtracSetDataAndAcquireHandle", open); h.add(A, "sceAtracReleaseHandle", +[](Env& e, i32 id) -> u32 { return all(e).t.erase(id) ? 0 : BAD_HANDLE; });
    h.add(A, "sceAtracDecode", decode); h.add(A, "sceAtracGetStreamInfo", stream); h.add(A, "sceAtracAddStreamData", added);
    h.add(A, "sceAtracGetVacantSize", +[](Env& e, i32 id, Ptr<u32> n) -> u32 { TUNE; if (!n) return BAD_POINTER; n.write(e, t->vacant()); return 0; });
    // A second buffer is for what comes after a loop. Here that's read in its turn like the rest, so it's never asked for.
    h.add(A, "sceAtracIsSubBufferNeeded", +[](Env& e, i32 id) -> u32 { TUNE; return 0; }); h.add(A, "sceAtracGetSubBufferInfo", +[](Env& e, i32 id, u32, u32, u32) -> u32 { TUNE; return NO_SUB; }); h.add(A, "sceAtracSetSubBuffer", +[](Env& e, i32 id, u32, u32) -> u32 { TUNE; return NO_SUB; });
    h.add(A, "sceAtracSetLoopNum", set_loops); h.add(A, "sceAtracSetOutputSamples", +[](Env& e, i32 id, u32 n) -> u32 { TUNE; if (!n || n > 2048) return BAD_OUTPUT; t->output = n; return 0; }); h.add(A, "sceAtracGetContentInfo", content); h.add(A, "sceAtracResetNextOutputPosition", restart);
    h.add(A, "sceAtracGetLoopInfo", +[](Env& e, i32 id, Ptr<u32> n, Ptr<u32> s) -> u32 { TUNE; if (n) n.write(e, u32(t->loops_left)); if (s) s.write(e, t->whole); return 0; });
    h.add(A, "sceAtracGetOutputSamples", +[](Env& e, i32 id, Ptr<u32> n) -> u32 { TUNE; if (!n) return BAD_POINTER; n.write(e, t->output); return 0; });
    h.add(A, "sceAtracGetNextOutputPosition", +[](Env& e, i32 id, Ptr<u32> n) -> u32 { TUNE; if (!n) return BAD_POINTER; if (t->over) return ALL_DECODED; n.write(e, u32(std::max(t->at, std::max<i64>(t->skip_to, 0)))); return 0; });
    h.add(A, "sceAtracGetRemainSamples", +[](Env& e, i32 id, Ptr<u64> n) -> u32 { TUNE; if (!n) return BAD_POINTER; const i64 at = std::max<i64>(t->at, 0); n.write(e, t->loops_left < 0 ? ~u64(0) : u64(t->end + 1 - at + (t->loop_start >= 0 ? t->loops_left * (t->loop_end + 1 - t->loop_start) : 0))); return 0; });
    h.add(A, "sceAtracGetOutputableSamples", +[](Env& e, i32 id, Ptr<u64> n) -> u32 { TUNE; if (!n) return BAD_POINTER; n.write(e, t->whole && t->all_in() ? (t->loops_left < 0 ? ~u64(0) : u64(t->end + 1 - std::max<i64>(t->at, 0))) : (t->written - t->used) / t->each * t->samples); return 0; });
    h.add(A, "sceAtracGetDecoderStatus", +[](Env& e, i32 id, Ptr<u32> s) -> u32 { TUNE; if (!s) return BAD_POINTER; s.write(e, t->status()); return 0; });
    h.add(A, "sceAtracGetInternalError", +[](Env& e, i32 id, Ptr<u32> s) -> u32 { TUNE; if (!s) return BAD_POINTER; s.write(e, u32(t->broken)); return 0; });
}
