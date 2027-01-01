// SPDX-License-Identifier: GPL-3.0-or-later
// SceAvPlayer, which plays films. The program asks for each picture and piece of sound when it wants one, and shows them itself.
#include "hle.h"
#include "film.h"
#include <cstring>
#include <deque>
#define K e.kernel

namespace {
constexpr u32 SVC_FILM = Hle::INTERNAL + 3, BAD = 0x806A0001, PICTURES = 3, SOUNDS = 8;
enum : u32 { Stopped = 1, Ready = 2, Playing = 3, Paused = 4 };
struct Film {
    u32 object = 0, callback = 0, thread = 0, code = 0, wait = 0; std::deque<u32> events; std::unique_ptr<film::Player> player;
    bool automatic = false, looping = false, want[2]{}, active = false, playing = false, paused = false; i64 zero = 0, paused_at = 0;
    u32 pictures = 0, sounds = 0, sound_room = 0, picture_n = 0, sound_n = 0;
    std::vector<u32> streams; // 0 for pictures, 1 for sound
    // A program can keep its films inside a file of its own, and give functions to read them with. They're fetched whole, by the player's thread, before the film's ready.
    u32 from[5]{}, room = 0; std::string name; enum Step { Nothing, Opening, Measuring, Reading, Closing } step = Nothing; bool asked = false; u64 size = 0; Bytes got;
    i64 now(Env& e) const { return !playing ? 0 : paused ? paused_at : i64(K.now()) - zero; }
};
std::map<u32, Film>& films(Env& e) { if (!e.films) e.films = std::make_shared<std::map<u32, Film>>(); return *std::static_pointer_cast<std::map<u32, Film>>(e.films); }
Film* find(Env& e, u32 id) { auto it = films(e).find(id); return it == films(e).end() ? nullptr : &it->second; }
void tell(Env& e, Film& f, u32 what) { if (f.callback) { f.events.push_back(what); K.wake(f.wait); } }

// The player tells the program about each stage from a thread of its own.
u32 open(Env& e, u32 p) {
    if (!p) return 0;
    u32 id = K.new_uid(); Film& f = films(e)[id]; f.object = e.mem.read<u32>(p + 40); f.callback = e.mem.read<u32>(p + 44); f.automatic = e.mem.read<u8>(p + 60) || !f.callback; // (with nobody to tell that it's ready, it starts by itself: Danganronpa)
    f.wait = K.new_uid();
    for (u32 i = 0; i < 5; i++) f.from[i] = e.mem.read<u32>(p + 20 + i * 4); // whose, open, close, read, size
    if (!f.from[1] || !f.from[3] || !f.from[4]) f.from[1] = 0;
    if (f.callback || f.from[1]) { //  loop: svc next (r0-r4: whose, what, which source, nothing, who to call);  blx r4;  b loop;  nobody: bx lr
        f.code = e.mem.allocate(0x1000, "film"); if (!f.code) return 0;
        const u32 c[] = {0xEF000000 | SVC_FILM, 0xE12FFF34, 0xEAFFFFFC, 0xE12FFF1E}; std::memcpy(e.mem.host(f.code, sizeof c), c, sizeof c); e.cpu.invalidate(f.code, sizeof c);
        u32 error = 0; Thread* t = K.create_thread("SceAvPlayer", f.code, 160, 0x10000, 0, 0, error); if (!t) return 0;
        f.thread = t->uid; K.start_thread(*t, 0, 0);
    }
    return id;
}
void have(Env& e, u32 id, std::shared_ptr<Vfs::File> file);
// The next of the program's own functions to call for a film that it reads itself, having had the answer to the one before. False when there's nothing (more) to call.
bool fetch(Env& e, Film& f) {
    auto& r = e.cpu.regs(); constexpr u32 EACH = 1 << 20;
    auto done = [&](bool good) { auto file = good ? std::make_shared<Vfs::File>() : nullptr; if (file) { file->info.size = f.got.size(); file->bytes = std::move(f.got); } f.got = {}; f.step = Film::Nothing; u32 id = 0; for (auto& [i, x] : films(e)) if (&x == &f) id = i; have(e, id, file); };
    auto read = [&] { const u32 n = u32(std::min<u64>(EACH, f.size - f.got.size())); const u64 at = f.got.size(); r[0] = f.from[0]; r[1] = f.room; r[2] = u32(at); r[3] = u32(at >> 32); e.mem.write<u32>(r[13], n); r[4] = f.from[3]; };
    if (f.step == Film::Nothing) return false;
    if (!f.room && !(f.room = e.mem.allocate(EACH + 0x1000, "film file"))) { done(false); return false; }
    if (!f.asked) { // the first time
        r[13] -= 16; std::memset(e.mem.host(f.room + EACH, 0x1000), 0, 0x1000); std::memcpy(e.mem.host(f.room + EACH, 0x1000), f.name.data(), std::min<size_t>(f.name.size(), 0xFFF));
        f.asked = true; r[0] = f.from[0]; r[1] = f.room + EACH; r[4] = f.from[1]; f.step = Film::Opening; return true;
    }
    auto end = [&](bool good) { r[13] += 16; f.asked = false; done(good); return false; };
    if (f.step == Film::Opening) { if (i32(r[0]) < 0) return end(false); f.step = Film::Measuring; r[0] = f.from[0]; r[4] = f.from[4]; return true; }
    if (f.step == Film::Measuring) { f.size = r[0] | u64(r[1]) << 32; if (!f.size || f.size > u64(1) << 30) return end(false); f.got.clear(); f.got.reserve(f.size); f.step = Film::Reading; read(); return true; }
    if (f.step == Film::Reading) {
        const i32 n = i32(r[0]); if (n <= 0 || u32(n) > EACH) f.size = f.got.size(); else { const u8* q = e.mem.host(f.room, u32(n)); f.got.insert(f.got.end(), q, q + n); }
        if (f.got.size() < f.size) { read(); return true; }
        if (!f.from[2]) return end(!f.got.empty());
        f.step = Film::Closing; r[0] = f.from[0]; r[4] = f.from[2]; return true;
    }
    return end(!f.got.empty());
}
void next_event(Env& e) {
    Film* f = nullptr; for (auto& [id, x] : films(e)) if (x.thread == K.current->uid) f = &x;
    if (!f) { K.exit_current(0, true); return; }
    if (fetch(e, *f)) return;
    auto& r = e.cpu.regs(); r[4] = f->callback; r[0] = f->object; r[2] = r[3] = 0;
    if (!f->events.empty()) { r[1] = f->events.front(); f->events.pop_front(); return; }
    r[1] = 0; r[4] = f->code + 12; K.wait(f->wait, [f](u32&) { return !f->events.empty() || f->step != Film::Nothing; }); // and then round again
}
void finish(Env& e, Film& f) { if (!f.active) return; f.active = f.playing = false; tell(e, f, Stopped); }
u32 start(Env& e, u32 id) {
    Film* f = find(e, id); if (!f) return BAD;
    if (f->step != Film::Nothing) { f->automatic = true; return 0; } // it's still being fetched
    if (!f->player) { tell(e, *f, Playing); finish(e, *f); return 0; } // one that can't be played is over at once
    if (f->playing) return 0;
    if (!f->want[0] && !f->want[1]) f->want[0] = f->want[1] = true;
    f->player->enable(f->want[0], f->want[1]); f->player->start(0, f->looping); f->playing = true; f->paused = false; f->zero = i64(K.now()); tell(e, *f, Playing); return 0;
}
u32 add(Env& e, u32 id, Str name) {
    Film* f = find(e, id); if (!f) return BAD;
    f->name = name.get(e); f->player.reset(); f->streams.clear(); f->playing = false; f->active = true;
    if (f->from[1]) { if (f->step == Film::Nothing) { f->step = Film::Opening; f->asked = false; K.wake(f->wait); } return 0; }
    std::shared_ptr<Vfs::File> file; if (u32 r = e.vfs.open(f->name, 1, file)) { logf(Log::Info, "film %s: %08x", f->name.c_str(), r); file = nullptr; }
    have(e, id, file); return 0;
}
void have(Env& e, u32 id, std::shared_ptr<Vfs::File> file) {
    Film* f = find(e, id); if (!f) return; const std::string& n = f->name;
    try {
        if (!file) throw Error("it can't be opened");
        f->player = film::open(file); const auto& i = f->player->info(); if (i.video) f->streams.push_back(0); if (i.audio) f->streams.push_back(1);
        logf(Log::Info, "film %s: %u x %u, sound at %u, %.1f seconds", n.c_str(), i.width, i.height, i.rate, double(i.length_ms) / 1000);
    } catch (const std::exception& x) { e.problem("A film couldn't be played, " + n + ": " + x.what() + "."); }
    tell(e, *f, Ready); if (f->automatic) start(e, id);
}
bool going(Env& e, Film* f) { // and notices when it's over
    if (!f || !f->playing) return false;
    bool over = f->player->over(f->now(e)); if (auto t = f->player->trouble(); !t.empty()) e.problem("A film stopped: " + t + ".");
    if (over) finish(e, *f);
    return f->playing;
}
void describe(Env& e, const Film& f, u32 stream, u32 at, u32 bytes) { // 16 bytes about a stream
    const auto& i = f.player->info(); std::memset(e.mem.host(at, 16), 0, 16);
    if (!stream) { e.mem.write<u32>(at, i.width); e.mem.write<u32>(at + 4, i.height); e.mem.write<float>(at + 8, i.height ? float(i.width) / float(i.height) : 1); }
    else { e.mem.write<u16>(at, u16(i.channels)); e.mem.write<u32>(at + 4, i.rate); e.mem.write<u32>(at + 8, bytes); }
}
void give(Env& e, const Film& f, u32 out, u32 stream, u32 data, u32 bytes, i64 us) { e.mem.write<u32>(out, data); e.mem.write<u32>(out + 4, 0); e.mem.write<u64>(out + 8, u64(std::max<i64>(us, 0) / 1000)); describe(e, f, stream, out + 16, bytes); }
u32 picture(Env& e, u32 id, u32 out) {
    Film* f = find(e, id); if (!out || !going(e, f) || f->paused) return 0;
    film::Picture p; if (!f->player->picture(f->now(e), p)) return 0;
    const u32 n = u32(p.data.size()), each = (n + 0xFFF) & ~0xFFFu; if (!f->pictures) f->pictures = e.mem.allocate(each * PICTURES, "film pictures");
    if (!f->pictures) return 0;
    u32 at = f->pictures + each * (f->picture_n++ % PICTURES); std::memcpy(e.mem.host(at, n), p.data.data(), n); give(e, *f, out, 0, at, n, p.at_us); return 1;
}
// The newer way of asking says more: the frames a second, how much of each edge isn't part of the picture, how far apart the lines are, and the bits a colour.
u32 picture_ex(Env& e, u32 id, u32 out) {
    if (!out || !picture(e, id, out)) return 0;
    const auto& i = find(e, id)->player->info(); std::memset(e.mem.host(out + 28, 68), 0, 68); e.mem.write<u32>(out + 52, i.width); e.mem.write<u8>(out + 56, 8); e.mem.write<u8>(out + 57, 8); return 1;
}
u32 sound(Env& e, u32 id, u32 out) {
    Film* f = find(e, id); if (!out || !going(e, f) || f->paused) return 0;
    film::Sound s; if (!f->player->sound(f->now(e), s)) return 0;
    const u32 n = u32(s.data.size() * 2); if (!f->sounds) { f->sound_room = std::max(0x4000u, (n + 0xFFF) & ~0xFFFu); f->sounds = e.mem.allocate(f->sound_room * SOUNDS, "film sound"); }
    if (!f->sounds || n > f->sound_room) return 0;
    u32 at = f->sounds + f->sound_room * (f->sound_n++ % SOUNDS); std::memcpy(e.mem.host(at, n), s.data.data(), n); give(e, *f, out, 1, at, n, s.at_us); return 1;
}
u32 close(Env& e, u32 id) {
    Film* f = find(e, id); if (!f) return BAD;
    if (Thread* x = f->thread ? K.thread(f->thread) : nullptr) { x->state = TState::Dormant; K.delete_thread(f->thread); }
    for (u32 m : {f->pictures, f->sounds, f->code, f->room}) if (m) e.mem.release(m);
    films(e).erase(id); return 0;
}
}

void register_films(Hle& h) {
    const char* A = "SceAvPlayer";
    h.add_internal(SVC_FILM, next_event); h.add(A, "sceAvPlayerInit", open); h.add(A, "sceAvPlayerAddSource", add); h.add(A, "sceAvPlayerStart", start); h.add(A, "sceAvPlayerClose", close);
    h.add(A, "sceAvPlayerStop", +[](Env& e, u32 id) -> u32 { Film* f = find(e, id); if (!f) return BAD; finish(e, *f); return 0; });
    h.add(A, "sceAvPlayerPause", +[](Env& e, u32 id) -> u32 { Film* f = find(e, id); if (!f) return BAD; if (f->playing && !f->paused) { f->paused_at = f->now(e); f->paused = true; tell(e, *f, Paused); } return 0; });
    h.add(A, "sceAvPlayerResume", +[](Env& e, u32 id) -> u32 { Film* f = find(e, id); if (!f) return BAD; if (f->playing && f->paused) { f->paused = false; f->zero = i64(K.now()) - f->paused_at; tell(e, *f, Playing); } return 0; });
    h.add(A, "sceAvPlayerSetLooping", +[](Env& e, u32 id, u32 on) -> u32 { Film* f = find(e, id); if (!f) return BAD; f->looping = on & 255; return 0; }); // (takes effect when it starts)
    h.add(A, "sceAvPlayerSetTrickSpeed", +[](Env& e, u32 id, u32) -> u32 { return find(e, id) ? 0u : BAD; });
    h.add(A, "sceAvPlayerEnableStream", +[](Env& e, u32 id, u32 n) -> u32 { Film* f = find(e, id); if (!f || n >= f->streams.size()) return BAD; f->want[f->streams[n]] = true; return 0; });
    h.add(A, "sceAvPlayerDisableStream", +[](Env& e, u32 id, u32 n) -> u32 { Film* f = find(e, id); if (!f || n >= f->streams.size()) return BAD; f->want[f->streams[n]] = false; return 0; });
    h.add(A, "sceAvPlayerJumpToTime", +[](Env& e, u32 id, u64 ms) -> u32 { Film* f = find(e, id); if (!f) return BAD; if (f->playing) { i64 to = i64(ms) * 1000; f->player->start(to, f->looping); f->zero = i64(K.now()) - to; f->paused_at = to; } return 0; });
    h.add(A, "sceAvPlayerIsActive", +[](Env& e, u32 id) -> u32 { Film* f = find(e, id); going(e, f); return f && f->active; }); // from when it has something to play
    h.add(A, "sceAvPlayerCurrentTime", +[](Env& e, u32 id) -> u64 { Film* f = find(e, id); return f ? u64(f->now(e) / 1000) : 0; });
    h.add(A, "sceAvPlayerStreamCount", +[](Env& e, u32 id) -> u32 { Film* f = find(e, id); return f ? u32(f->streams.size()) : BAD; });
    h.add(A, "sceAvPlayerGetStreamInfo", +[](Env& e, u32 id, u32 n, u32 out) -> u32 { Film* f = find(e, id); if (!f || !out || n >= f->streams.size()) return BAD; e.mem.write<u32>(out, f->streams[n]); e.mem.write<u32>(out + 4, 0); describe(e, *f, f->streams[n], out + 8, 0); e.mem.write<u64>(out + 24, f->player->info().length_ms); e.mem.write<u64>(out + 32, 0); return 0; });
    h.add(A, "sceAvPlayerGetVideoData", picture); h.add(A, "sceAvPlayerGetVideoDataEx", picture_ex); h.add(A, "sceAvPlayerGetAudioData", sound);
}
