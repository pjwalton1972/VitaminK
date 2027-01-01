// SPDX-License-Identifier: GPL-3.0-or-later
// The pieces that early games play films with by themselves: SceMp4 takes a film apart, and the video and audio decoders each take what they're
// given. (Later ones leave it all to SceAvPlayer, in films.cpp.) SceMp4's functions have no public names. What they do was worked out from
// how a game calls them; times are in thousandths of a second throughout.
#include "hle.h"
extern "C" {
#include <libatrac9.h>
}
#include "film.h"
#include <chrono>
#include <cstring>
#include <deque>
#define K e.kernel

namespace {
constexpr u32 SVC_READ = Hle::INTERNAL + 4, PIECE = 0x40000, MP4_BAD = 0x80610901, VIDEO_BAD = 0x80620002, VIDEO_NONE = 0x8062000C, VIDEO_STREAM = 0x8062000D, AUDIO_BAD = 0x807F0002;
struct Reel { std::unique_ptr<film::Pieces> film; bool on[2]{}; size_t next = 0, now = ~size_t(0); };
struct Reading { u32 id = 0, back = 0, stack = 0, object = 0, open = 0, close = 0, read = 0, size = 0, path = 0, buffer = 0, stage = 0; u64 whole = 0; Bytes got; }; // a film that's coming in through the program's own functions
// A device's own decoder works by itself, and holds a few pieces back before the first comes out: so many as it's been found to. Beyond that, what's
// due is waited for, as a Vita's decoder would be, by the program's thread alone.
struct Holding { int in = 0, most = 0; std::chrono::steady_clock::time_point until; bool due() const { return in > most; } void start(int ms) { until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms); } bool late() { if (std::chrono::steady_clock::now() < until) return false; most = std::min(in, 24); return true; } };
struct Seeing { std::unique_ptr<film::Decoder> d; std::deque<film::Picture> ready; bool bad = false, last = false, over = false; Holding held; };
struct Hearing { std::unique_ptr<film::Decoder> d; film::Track track; std::vector<i16> left; Holding held; std::shared_ptr<void> atrac; Atrac9CodecInfo at9{}; u8 config[4]{}; }; // (the last three for ATRAC9, which we decode there and then)
struct Reels { std::map<u32, Reel> reels; std::map<u32, Reading> readings; std::map<u32, Seeing> seeing; std::map<u32, Hearing> hearing; std::deque<Bytes> heard; u32 code = 0; int early = -1; std::map<u32, std::pair<u32, u32>> pools; }; // readings: by thread
Reels& all(Env& e) { if (!e.reels) e.reels = std::make_shared<Reels>(); return *std::static_pointer_cast<Reels>(e.reels); }
Reel* find(Env& e, u32 id) { auto it = all(e).reels.find(id); return it == all(e).reels.end() ? nullptr : &it->second; }

bool start(Env& e, u32 id, std::shared_ptr<Vfs::File> f, const std::string& name) {
    try {
        Reel r; r.film = film::take_apart(std::move(f)); const auto& i = r.film->info(); logf(Log::Info, "film %s, to be taken apart: %u x %u, sound at %u, %.1f seconds", name.c_str(), i.width, i.height, i.rate, double(i.length_ms) / 1000);
        all(e).reels[id] = std::move(r); return true;
    } catch (const std::exception& x) { e.problem("A film couldn't be opened, " + name + ": " + x.what() + "."); return false; }
}
// The program may say how its files are read: an object, then functions to open, close, read (object, where to, place, how much) and give the size.
// We can't call those from here, so its thread goes by way of a small loop of ours, which asks what to call next until there's no more.
u32 open(Env& e, u32 path, Ptr<u32> files) {
    Reels& a = all(e); const u32 id = K.new_uid(); const std::string name = Str{path}.get(e);
    if (!files) { std::shared_ptr<Vfs::File> f; if (e.vfs.open(name, 1, f)) return 0; return start(e, id, f, name) ? id : 0; }
    if (!a.code) { // loop: svc next;  cmp r12, #0;  bxeq lr;  blx r12;  b loop
        a.code = e.mem.allocate(0x1000, "film reading"); if (!a.code) return 0;
        const u32 c[] = {0xEF000000 | SVC_READ, 0xE35C0000, 0x012FFF1E, 0xE12FFF3C, 0xEAFFFFFA}; std::memcpy(e.mem.host(a.code, sizeof c), c, sizeof c); e.cpu.invalidate(a.code, sizeof c);
    }
    Reading r; r.id = id; r.object = files.read(e); r.open = files.read(e, 1); r.close = files.read(e, 2); r.read = files.read(e, 3); r.size = files.read(e, 4); r.path = path; r.buffer = e.mem.allocate(PIECE, "film reading"); if (!r.buffer || !r.open || !r.read || !r.size) return 0;
    auto& g = e.cpu.regs(); r.back = g[14]; r.stack = g[13]; g[13] = (g[13] - 16) & ~7u; g[14] = a.code; a.readings[K.current->uid] = std::move(r); return 0; // (the answer comes at the end)
}
void read_on(Env& e) {
    Reels& a = all(e); auto it = a.readings.find(K.current->uid); auto& g = e.cpu.regs(); if (it == a.readings.end()) throw Error("a film's reading went astray");
    Reading& r = it->second; const u32 said = g[0], high = g[1]; bool over = false;
    auto call = [&](u32 f, u32 b = 0, u32 c = 0, u32 d = 0) { g[12] = f; g[0] = r.object; g[1] = b; g[2] = c; g[3] = d; };
    auto more = [&] { if (r.got.size() >= r.whole) return false; const u64 at = r.got.size(); e.mem.write<u32>(g[13], u32(std::min<u64>(PIECE, r.whole - at))); call(r.read, r.buffer, u32(at), u32(at >> 32)); return true; };
    switch (r.stage) {
    case 0: r.stage = 1; call(r.open, r.path); return;
    case 1: if (i32(said) < 0) { over = true; break; } r.stage = 2; call(r.size); return;
    case 2: r.whole = said | u64(high) << 32; if (!r.whole || r.whole > 512u << 20) { r.stage = 4; r.whole = 0; if (r.close) { call(r.close); return; } over = true; break; } r.got.reserve(size_t(r.whole)); r.stage = 3; more(); return;
    case 3: { const u32 n = i32(said) < 0 ? 0 : std::min(said, PIECE); const u8* p = e.mem.host(r.buffer, PIECE); r.got.insert(r.got.end(), p, p + n); if (n && more()) return; r.stage = 4; if (r.close) { call(r.close); return; } over = true; break; }
    default: over = true;
    }
    if (!over) return;
    u32 answer = 0; if (r.whole && r.got.size() >= r.whole) { auto f = std::make_shared<Vfs::File>(); f->info.size = r.got.size(); f->bytes = std::move(r.got); if (start(e, r.id, f, Str{r.path}.get(e))) answer = r.id; }
    e.mem.release(r.buffer); g[13] = r.stack; g[14] = r.back; g[12] = 0; g[0] = answer; a.readings.erase(it);
}
// Its times are in thousandths of a second, except in an early version, whose are in 90,000ths: told by the function that only that one has.
u64 ticks(Env& e, i64 us) { int& early = all(e).early; if (early < 0) { early = 0; for (auto& i : K.linker.imports) if (i.library == 0x8feacabd && i.nid == 0xd5b26179) early = 1; } return u64(std::max<i64>(0, us)) * (early ? 90 : 1) / 1000; }
i64 from_ticks(Env& e, u64 t) { ticks(e, 0); return i64(all(e).early ? t * 100 / 9 : t * 1000); }
u32 stream_info(Env& e, u32 id, u32 n, Ptr<u32> o) {
    Reel* r = find(e, id); const auto* i = r ? &r->film->info() : nullptr; if (!i || !o || n >= u32(i->video) + u32(i->audio)) return MP4_BAD;
    const bool video = i->video && !n; const film::Track& t = r->film->track(video); std::memset(e.mem.host(o.addr, 84), 0, 84); // (there's more room than that)
    o.write(e, video ? 0 : 1);
    if (video) { const u32 profile = t.sps.size() > 7 ? t.sps[5] : 77, level = t.sps.size() > 7 ? t.sps[7] : 30; const u32 v[] = {1, t.width, t.height, level, profile, 4, 4}; for (u32 k = 0; k < 7; k++) o.write(e, v[k], k + 1); o.write(e, 1, 12); }
    else { o.write(e, 2, 1); o.write(e, t.rate, 14); o.write(e, t.channels, 19); }
    for (u32 k = 0; k < 3; k++) e.mem.write<u8>(o.addr + 80 + k, u8("und"[k]));
    return 0;
}
u32 stream_info_old(Env& e, u32 id, u32 n, Ptr<u32> o) { // the same in an older layout, worked out from how Atelier Totori uses it. (What goes in 4, 5 and 8 isn't known)
    Reel* r = find(e, id); const auto* i = r ? &r->film->info() : nullptr; if (!i || !o || n >= u32(i->video) + u32(i->audio)) return MP4_BAD;
    const bool video = i->video && !n; const film::Track& t = r->film->track(video); std::memset(e.mem.host(o.addr, 64), 0, 64);
    o.write(e, video ? 0 : 1); o.write(e, video ? 1 : 2, 1); e.mem.write<u64>(o.addr + 48, ticks(e, i64(i->length_ms) * 1000));
    if (video) { o.write(e, t.width, 2); o.write(e, t.height, 3); o.write(e, 1, 4); o.write(e, 1, 5); o.write(e, t.sps.size() > 7 ? t.sps[5] : 77, 6); o.write(e, t.sps.size() > 7 ? t.sps[7] : 30, 7); } else { o.write(e, t.rate, 2); o.write(e, t.channels, 7); }
    for (u32 k = 0; k < 3; k++) e.mem.write<u8>(o.addr + 56 + k, u8("und"[k]));
    return 0;
}
u32 next_piece(Env& e, u32 id, Ptr<u32> o) { // 0: there's one; more: that was the last
    Reel* r = find(e, id); if (!r || !o) return MP4_BAD;
    const auto& v = r->film->all(); while (r->next < v.size() && !r->on[v[r->next].video ? 0 : 1]) r->next++;
    if (r->next >= v.size()) { r->now = ~size_t(0); return 1; }
    const film::Piece& p = v[r->now = r->next++]; const u64 at = ticks(e, p.at_us); const u32 size = u32(r->film->get(p).size());
    std::memset(e.mem.host(o.addr, 52), 0, 52); o.write(e, size, 2); e.mem.write<u64>(o.addr + 16, at); e.mem.write<u64>(o.addr + 24, at); o.write(e, p.key, 10); e.mem.write<u8>(o.addr + 44, u8(p.video ? 0 : r->film->info().video)); return 0;
}
u32 piece_data(Env& e, u32 id, u32 to) {
    Reel* r = find(e, id); if (!r || !to || r->now >= r->film->all().size()) return MP4_BAD;
    const Bytes b = r->film->get(r->film->all()[r->now]); if (!b.empty() && !r->film->all()[r->now].video) { auto& h = all(e).heard; h.push_back(b); if (h.size() > 1024) h.pop_front(); }
    if (!b.empty()) std::memcpy(e.mem.host(to, u32(b.size())), b.data(), b.size());
    return 0;
}
u32 jump(Env& e, u32 id, u64 when) { // to the last picture at or before then that can be started from
    Reel* r = find(e, id); if (!r) return MP4_BAD;
    const auto& v = r->film->all(); size_t to = 0; const bool video = r->film->info().video; const i64 us = from_ticks(e, when); for (size_t i = 0; i < v.size(); i++) if (v[i].video == video && v[i].key && v[i].at_us <= us) to = i;
    r->next = to; return 0;
}

// ---- Pictures. (A decoder is made at the first piece that says what they're like.)
film::Track look(const Bytes& b) {
    film::Track t; t.video = true; std::vector<size_t> marks; for (size_t i = 0; i + 3 < b.size(); i++) if (!b[i] && !b[i + 1] && b[i + 2] == 1) marks.push_back(i + 3);
    for (size_t k = 0; k < marks.size(); k++) { size_t from = marks[k], to = k + 1 < marks.size() ? marks[k + 1] - 3 : b.size(); while (to > from && !b[to - 1]) to--; const u32 kind = b[from] & 31; if (kind != 7 && kind != 8) continue; Bytes& o = kind == 7 ? t.sps : t.pps; o.insert(o.end(), {0, 0, 0, 1}); o.insert(o.end(), b.begin() + long(from), b.begin() + long(to)); }
    return t;
}
void take_pictures(Seeing& s) { for (;;) { film::Picture p; const auto got = s.d->take(&p, nullptr); if (got == film::Decoder::End) s.over = true; if (got != film::Decoder::Something) return; s.held.in--; s.ready.push_back(std::move(p)); } }
u32 give_picture(Env& e, Seeing& s, Ptr<u32> out) {
    out.write(e, 0); if (s.ready.empty() || !out.read(e, 1)) return 0;
    const Ptr<u32> list{out.read(e, 2)}, p{list.read(e)}; const film::Picture pic = std::move(s.ready.front()); s.ready.pop_front(); const u32 kind = p.read(e, 1), pitch = p.read(e, 2), w = p.read(e, 3), h = p.read(e, 4), at = p.read(e, 15); const size_t need = size_t(w) * h * 3 / 2;
    if (kind != 0x20 && kind != 0x10) { e.problem(fmt("A film's pictures are wanted in a way that isn't done yet (%x).", kind)); return VIDEO_BAD; }
    if (!at || pitch < w || !w || !h || w > 4096 || h > 4096) return VIDEO_BAD;
    // What comes out of the decoder is as wide as the film; the program has room for whole blocks of 16.
    const u32 fw = pic.width ? pic.width : w, fh = pic.height ? pic.height : h; if (pic.data.size() < size_t(fw) * fh * 3 / 2) return VIDEO_STREAM; (void)need;
    u8* o = e.mem.host(at, pitch * h * 3 / 2); const u32 cw = std::min(fw, w), ch = std::min(fh, h); std::memset(o, 16, size_t(pitch) * h); std::memset(o + size_t(pitch) * h, 128, size_t(pitch) * h / 2);
    const u8 *y = pic.data.data(), *uv = y + size_t(fw) * fh; for (u32 k = 0; k < ch; k++) std::memcpy(o + size_t(k) * pitch, y + size_t(k) * fw, cw);
    for (u32 k = 0; k < ch / 2; k++) {
        const u8* from = uv + size_t(k) * fw; if (kind == 0x20) { std::memcpy(o + size_t(pitch) * h + size_t(k) * pitch, from, cw); continue; }
        u8 *u = o + size_t(pitch) * h + size_t(k) * (pitch / 2), *v = u + size_t(pitch / 2) * (h / 2); for (u32 x = 0; x < cw / 2; x++) { u[x] = from[x * 2]; v[x] = from[x * 2 + 1]; } }
    p.write(e, fw, 5); p.write(e, fh, 6); p.write(e, 0, 7); p.write(e, w - cw, 8); p.write(e, 0, 9); p.write(e, h - ch, 10);
    const u64 t = u64(std::max<i64>(0, pic.at_us)); p.write(e, u32(t >> 32), 23); p.write(e, u32(t), 24); out.write(e, 1); return 0; // (we don't look at the times, only give them back)
}
u32 wait_picture(Env& e, u32 id, Ptr<u32> out) {
    K.poll_every(500, [&e, id, out](u32& r) {
        auto it = all(e).seeing.find(id); if (it == all(e).seeing.end()) { r = VIDEO_NONE; return true; }
        Seeing& s = it->second; try { take_pictures(s); } catch (const std::exception&) { s.bad = s.over = true; }
        if (s.ready.empty() && !s.over && !s.held.late()) return false;
        r = give_picture(e, s, out); return true; });
    return 0;
}
u32 see(Env& e, Ptr<u32> c, Ptr<u32> au, Ptr<u32> out) {
    auto it = all(e).seeing.find(c.read(e)); if (it == all(e).seeing.end()) return VIDEO_NONE;
    Seeing& s = it->second; if (!au || !out) return VIDEO_BAD;
    const u32 at = au.read(e, 4), n = au.read(e, 5); if (!at || !n || n > 16u << 20) return VIDEO_STREAM;
    const u8* p = e.mem.host(at, n); const Bytes b(p, p + n); const i64 t = i64(u64(au.read(e)) << 32 | au.read(e, 1));
    try {
        if (!s.d) { film::Track k = look(b); if (k.sps.empty() || !film::picture_size(k.sps, k.width, k.height)) { out.write(e, 0); return VIDEO_STREAM; } s.d = film::make_decoder_apart(k); }
        for (int tries = 0; !s.d->send(b, t); tries++) { take_pictures(s); if (tries > 200) return 0x8062000A; }
        s.held.in++; take_pictures(s);
    } catch (const std::exception& x) { if (!s.bad) e.problem(std::string("A film stopped: ") + x.what() + "."); s.bad = true; out.write(e, 0); return VIDEO_STREAM; }
    if (s.ready.empty() && s.held.due()) { s.held.start(40); return wait_picture(e, c.read(e), out); }
    return give_picture(e, s, out);
}
u32 see_last(Env& e, Ptr<u32> c, Ptr<u32> out) {
    auto it = all(e).seeing.find(c.read(e)); if (it == all(e).seeing.end()) return VIDEO_NONE;
    Seeing& s = it->second; try { if (s.d && !s.last) s.last = s.d->send({}, 0); if (s.d && s.ready.empty()) take_pictures(s); } catch (const std::exception&) { s.over = true; }
    if (s.d && s.ready.empty() && !s.over) { s.held.start(200); return wait_picture(e, c.read(e), out); }
    return give_picture(e, s, out);
}

// ---- Sound: raw AAC, a piece at a time
u32 hear_start(Env& e, Ptr<u32> c, u32 kind) {
    if (!c) return AUDIO_BAD;
    if (kind == 0x1003) { // ATRAC9, a superframe at a time
        const Ptr<u32> i{c.read(e, 9)}; if (!i) return AUDIO_BAD;
        Hearing h; std::memcpy(h.config, e.mem.host(i.addr + 4, 4), 4); h.atrac = std::shared_ptr<void>(Atrac9GetHandle(), [](void* p) { if (p) Atrac9ReleaseHandle(p); });
        if (!h.atrac || Atrac9InitDecoder(h.atrac.get(), h.config) || Atrac9GetCodecInfo(h.atrac.get(), &h.at9) || h.at9.superframeSize <= 0 || h.at9.channels < 1) return AUDIO_BAD;
        const u32 ch = u32(h.at9.channels), bytes = u32(h.at9.superframeSize), frames = u32(h.at9.framesInSuperframe), samples = u32(h.at9.frameSamples) * frames, rate = u32(h.at9.samplingRate);
        i.write(e, ch, 2); i.write(e, u32(u64(bytes) * 8 * rate / samples), 3); i.write(e, rate, 4); i.write(e, bytes, 5); i.write(e, frames, 6);
        const u32 id = K.new_uid(); all(e).hearing[id] = std::move(h); c.write(e, id, 1); c.write(e, bytes, 4); c.write(e, samples * 2 * ch, 7); return 0;
    }
    if (kind != 0x1005) { e.problem(fmt("Sound of kind %x isn't decoded for programs yet.", kind)); return AUDIO_BAD; }
    const Ptr<u32> i{c.read(e, 9)}; if (!i) return AUDIO_BAD;
    Hearing h; h.track.channels = std::clamp(i.read(e, 2), 1u, 2u); h.track.rate = i.read(e, 3); static const u32 rates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000}; u32 r = 0; while (r < 12 && rates[r] != h.track.rate) r++; if (r == 12) return AUDIO_BAD;
    const u32 v = 2u << 11 | r << 7 | h.track.channels << 3; h.track.config = {u8(v >> 8), u8(v)};
    try { h.d = film::make_decoder_apart(h.track); } catch (const std::exception& x) { e.problem(std::string("Sound couldn't be decoded: ") + x.what() + "."); return AUDIO_BAD; }
    const u32 id = K.new_uid(); all(e).hearing[id] = std::move(h); c.write(e, id, 1); c.write(e, 1536, 4); c.write(e, 1024 * 2 * h.track.channels, 7); return 0;
}
void take_sound(Hearing& h) { for (;;) { film::Sound s; if (h.d->take(nullptr, &s) != film::Decoder::Something) return; h.held.in--; h.left.insert(h.left.end(), s.data.begin(), s.data.end()); } }
void give_sound(Env& e, Hearing& h, u32 to, u32 want) {
    i16* o = reinterpret_cast<i16*>(e.mem.host(to, want * 2)); const size_t n = std::min<size_t>(want, h.left.size()); std::memcpy(o, h.left.data(), n * 2); std::memset(o + n, 0, (want - n) * 2); h.left.erase(h.left.begin(), h.left.begin() + long(n));
}
u32 hear(Env& e, Ptr<u32> c) {
    auto it = all(e).hearing.find(c.read(e, 1)); if (it == all(e).hearing.end()) return AUDIO_BAD;
    if (Hearing& h = it->second; h.atrac) {
        const u32 from = c.read(e, 2), to = c.read(e, 5), each = u32(h.at9.frameSamples * h.at9.channels), n = u32(h.at9.framesInSuperframe); if (!from || !to) return AUDIO_BAD;
        const u8* p = e.mem.host(from, u32(h.at9.superframeSize)); std::vector<i16> pcm(size_t(each) * n); int used = 0;
        for (u32 k = 0; k < n; k++) { int took = 0; if (Atrac9Decode(h.atrac.get(), p + used, &pcm[size_t(k) * each], &took)) { Atrac9InitDecoder(h.atrac.get(), h.config); return AUDIO_BAD; } used += took; }
        std::memcpy(e.mem.host(to, each * n * 2), pcm.data(), pcm.size() * 2); c.write(e, u32(h.at9.superframeSize), 3); c.write(e, each * n * 2, 6); return 0;
    }
    Hearing& h = it->second; const u32 from = c.read(e, 2), to = c.read(e, 5), most = c.read(e, 4) ? std::min(c.read(e, 4), 8192u) : 1536, want = 1024 * h.track.channels; if (!from || !to) return AUDIO_BAD;
    // Its own size isn't said, only the most that it can be. A device's decoder may take what's after it in the buffer for more sound, so if it's
    // one that we handed over ourselves not long ago, we go by that.
    const u8* p = e.mem.host(from, most); u32 size = most; const auto& known = all(e).heard; for (auto k = known.rbegin(); k != known.rend(); ++k) if (k->size() <= most && !std::memcmp(k->data(), p, k->size())) { size = u32(k->size()); break; }
    const Bytes b(p, p + size); c.write(e, size, 3); c.write(e, want * 2, 6);
    try { for (int tries = 0; !h.d->send(b, 0) && tries < 100; tries++) take_sound(h); h.held.in++; take_sound(h); } catch (const std::exception&) { return AUDIO_BAD; }
    if (h.left.size() < want && h.held.due()) {
        h.held.start(40); const u32 id = c.read(e, 1);
        K.poll_every(500, [&e, id, to, want](u32& r) {
            auto it = all(e).hearing.find(id); r = 0; if (it == all(e).hearing.end()) { r = AUDIO_BAD; return true; }
            Hearing& h = it->second; try { take_sound(h); } catch (const std::exception&) { r = AUDIO_BAD; return true; }
            if (h.left.size() < want && !h.held.late()) return false;
            give_sound(e, h, to, want); return true; });
        return 0;
    }
    give_sound(e, h, to, want); return 0;
}
}

void register_reels(Hle& h) {
    const char *M = "8feacabd", *V = "SceVideodecUser", *A = "SceAudiodecUser", *C = "SceCodecEngineUser";
    h.add_internal(SVC_READ, read_on);
    h.add(M, "05474af0", open);
    h.add(M, "30e49e4d", +[](Env& e, u32 id, Ptr<u32> n, u32 length) -> u32 { Reel* r = find(e, id); if (!r) return MP4_BAD; const auto& i = r->film->info(); if (n) n.write(e, u32(i.video) + u32(i.audio)); if (length) e.mem.write<u64>(length, ticks(e, i64(i.length_ms) * 1000)); return 0; });
    h.add(M, "8be0e3d3", stream_info); h.add(M, "d5b26179", stream_info_old);
    h.add(M, "609e57ad", +[](Env& e, u32 id, u32 n, u32 on) -> u32 { Reel* r = find(e, id); if (!r || n > 1) return MP4_BAD; r->on[r->film->info().video ? n : 1] = on != 0; return 0; });
    h.add(M, "20a01112 32a15788 40c64dc0", next_piece); // (the other two are for going fast, forwards or back)
    h.add(M, "d092a066", piece_data);
    h.add(M, "96676ba0", +[](Env& e, u32 id, u32, u64 ms) { return jump(e, id, ms); });
    h.add(M, "40351e1a", +[](Env& e, u32 id) { return jump(e, id, 0); });
    h.add(M, "d2871f1c cb91cebc 94e1305d efe299c9 a870587f 920623c8 a7c09746 6b69f900", +[](Env&, u32) { return 0u; }); // stopping, and going fast or not
    h.add(M, "7b4832fe", +[](Env& e, u32 id) { return all(e).reels.erase(id) ? 0u : MP4_BAD; });

    // Memory for the decoders. Ours don't need any, but programs share out what they've set aside.
    h.add(C, "sceCodecEngineOpenUnmapMemBlock", +[](Env& e, u32 p, u32 n) { const u32 id = K.new_uid(); all(e).pools[id] = {p, p + n}; return id; });
    h.add(C, "sceCodecEngineCloseUnmapMemBlock", +[](Env& e, u32 id) { return all(e).pools.erase(id) ? 0u : 0x80600001u; });
    h.add(C, "sceCodecEngineAllocMemoryFromUnmapMemBlock", +[](Env& e, u32 id, u32 n, u32 align) -> u32 { auto it = all(e).pools.find(id); if (it == all(e).pools.end()) return 0; align = std::max(align, 1u); auto& [at, end] = it->second; const u32 a = (at + align - 1) / align * align; if (a + n > end) return 0; at = a + n; return a; });
    h.add(C, "sceCodecEngineFreeMemoryFromUnmapMemBlock", +[](Env&, u32, u32) { return 0u; });

    h.add(V, "sceVideodecQueryMemSize sceAvcdecQueryDecoderMemSize", +[](Env& e, u32 kind, u32, Ptr<u32> n) { if (kind != 0x1001 || !n) return VIDEO_BAD; n.write(e, 0x100000); return 0u; });
    h.add(V, "sceVideodecInitLibrary", +[](Env&, u32 kind, u32) { return kind == 0x1001 ? 0u : VIDEO_BAD; });
    h.add(V, "sceVideodecInitLibraryWithUnmapMem", +[](Env&, u32 kind, u32, u32) { return kind == 0x1001 ? 0u : VIDEO_BAD; });
    h.add(V, "sceVideodecTermLibrary", +[](Env&, u32) { return 0u; });
    h.add(V, "sceAvcdecCreateDecoder", +[](Env& e, u32 kind, Ptr<u32> c, u32) { if (kind != 0x1001 || !c) return VIDEO_BAD; const u32 id = K.new_uid(); all(e).seeing[id]; c.write(e, id); return 0u; });
    h.add(V, "sceAvcdecDeleteDecoder", +[](Env& e, Ptr<u32> c) { return all(e).seeing.erase(c.read(e)) ? 0u : VIDEO_NONE; });
    h.add(V, "sceAvcdecDecodeAvailableSize", +[](Env&, u32) { return 0x100000u; });
    h.add(V, "sceAvcdecDecode", see); h.add(V, "sceAvcdecDecodeStop", see_last);
    h.add(V, "sceAvcdecDecodeFlush", +[](Env& e, Ptr<u32> c) { auto it = all(e).seeing.find(c.read(e)); if (it == all(e).seeing.end()) return VIDEO_NONE; it->second = {}; return 0u; });

    h.add(A, "sceAudiodecInitLibrary", +[](Env&, u32, u32) { return 0u; }); h.add(A, "sceAudiodecTermLibrary", +[](Env&, u32) { return 0u; });
    h.add(A, "sceAudiodecGetContextSize", +[](Env&, u32, u32) { return 0x8000u; });
    h.add(A, "sceAudiodecCreateDecoder", hear_start); h.add(A, "sceAudiodecCreateDecoderExternal", hear_start);
    h.add(A, "sceAudiodecDecode", hear);
    h.add(A, "sceAudiodecDecodeNFrames", +[](Env& e, Ptr<u32> c, u32 n) -> u32 { // one after another
        const u32 from = c.read(e, 2), to = c.read(e, 5); u32 in = 0, out = 0, r = 0;
        for (u32 i = 0; i < n && !r; i++) { c.write(e, from + in, 2); c.write(e, to + out, 5); r = hear(e, c); if (!r) { in += c.read(e, 3); out += c.read(e, 6); } }
        c.write(e, from, 2); c.write(e, to, 5); c.write(e, in, 3); c.write(e, out, 6); return r; });
    h.add(A, "sceAudiodecClearContext", +[](Env& e, Ptr<u32> c) { auto it = all(e).hearing.find(c.read(e, 1)); if (it == all(e).hearing.end()) return AUDIO_BAD; it->second.left.clear(); if (it->second.atrac) Atrac9InitDecoder(it->second.atrac.get(), it->second.config); return 0u; });
    h.add(A, "sceAudiodecGetInternalError", +[](Env&, u32, Ptr<u32>) { return 0u; });
    h.add(A, "sceAudiodecDeleteDecoder", +[](Env& e, Ptr<u32> c) { return all(e).hearing.erase(c.read(e, 1)) ? 0u : AUDIO_BAD; });
    h.add(A, "sceAudiodecDeleteDecoderExternal", +[](Env& e, Ptr<u32> c, Ptr<u32> context) { if (context) context.write(e, 0); return all(e).hearing.erase(c.read(e, 1)) ? 0u : AUDIO_BAD; });
}
