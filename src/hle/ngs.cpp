// SPDX-License-Identifier: GPL-3.0-or-later
// SceNgs, the Vita's sound engine. A program makes racks of voices, joins them up with patches (players into mixers, mixers
// into effects, everything into a master), and asks for a grain of sound at a time, which it plays through SceAudio itself.
// The calls are described in vita-headers. What's inside the players' and the reverb's parameters isn't, and was worked out
// from how a game fills them in.
#include "hle.h"
#include "compressor.h"
#include "echo.h"
#include "ready.h"
#include "filter.h"
#include "libatrac9.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#define K e.kernel

namespace {
enum : u32 { BAD_PARAM = 0x804A0002, BAD_ALIGNMENT = 0x804A0003, NO_ASSETS = 0x804A0006, NOT_AVAILABLE = 0x804A0007, LOCKED = 0x804A0008, WRONG_SYSTEM = 0x804A000B, BAD_HANDLE = 0x804A000C, BAD_SIZE = 0x804A000D, NO_PATCH = 0x804A000E, WRONG_PARAMS = 0x804A000F, BAD_STATE = 0x804A0010 };
enum Kind : u32 { Wave, Atrac9, SimpleWave, SimpleAtrac9, Scream, ScreamAtrac9, Mix, Master, Reverb, Squash, SquashByAnother, Equal, Distort, Other };
constexpr u32 PCM_PARAMS = 0x5CE6, ATRAC9_PARAMS = 0x5CAA, REVERB_PARAMS = 0x5CE7, ENVELOPE_PARAMS = 0x5CE3, DISTORTION_PARAMS = 0x5CE2, FILTER_PARAMS = 0x5CE4, EQ_PARAMS = 0x5CEC, SEND_PARAMS = 0x5CE5, COMPRESSOR_PARAMS = 0x5CE1, ECHO_PARAMS = 0x5CEB; // the low halves of 0x0101....
constexpr u32 MODULES = 12, MODULE_ROOM = 0x100, VOICE_ROOM = 0x40 + MODULES * MODULE_ROOM, RACK_ROOM = 0x100;
constexpr u32 DEFINITION = 0x4E470000, SVC_NEXT = Hle::INTERNAL + 2;
constexpr int MAX_GRAIN = 512;
using Grain = std::array<float, MAX_GRAIN * 2>;

const i16 HEVAG[128][4] = {
#include "../generated/hevag.inc"
};

struct Atrac {
    void* h = nullptr; Atrac9CodecInfo info{}; u32 config = 0;
    bool open(u32 c) {
        if (h && c == config) return true;
        close(); config = c; h = Atrac9GetHandle(); u8 b[4]; std::memcpy(b, &c, 4);
        if (h && !Atrac9InitDecoder(h, b) && !Atrac9GetCodecInfo(h, &info) && info.superframeSize > 0 && info.channels >= 1 && info.channels <= 2) return true;
        close(); return false;
    }
    void close() { if (h) Atrac9ReleaseHandle(h); h = nullptr; }
    ~Atrac() { close(); }
};

// Plays a chain of up to four buffers of sound, each some number of times, as PCM, ADPCM or ATRAC9.
struct Player {
    int buffer = 0; u32 at = 0; int loops = 0; bool done = false, fresh = true; double phase = 0;
    std::vector<float> ready; size_t used = 0;          // stereo, at the sound's own rate
    int history[2][4]{}; Atrac atrac; std::vector<i16> pcm; Bytes carry; // carry: the start of a piece of ATRAC9 that goes on in the next buffer
    u32 eaten = 0, made = 0; int point = 0; float into = 0, level = 1, fell_from = -1, fell = 0; // bytes used and samples made; where its envelope is, and its release
    void reset() { eaten = made = 0; point = 0; into = 0; level = 1; fell_from = -1; fell = 0; buffer = 0; at = 0; loops = 0; done = false; fresh = true; phase = 0; ready.clear(); used = 0; std::memset(history, 0, sizeof history); carry.clear(); atrac.close(); }
};

// A room, described the way that I3DL2 and EAX do it: levels in hundredths of a decibel, times in seconds. The first echoes are those
// of a real Vita, each side's from its own sound; the rest dies away in our own way, but as loud and as long as there (tests/questions).
struct Room {
    static constexpr int LINES = 8; std::vector<float> line[LINES], early[2]; int at[LINES]{}, eat = 0; float low[LINES]{}, in_low[2]{}, gain[LINES]{}; std::array<float, 17> set{}; bool ready = false;
    float room = 0, refl = 0, late = 0, dry = 1, damp = 0, in_damp = 0, feed_in = 0; int refl_delay = 0, late_delay = 0, taps[2][7]{};
    static float level(float mb) { return mb <= -9999 ? 0.f : std::pow(10.f, mb / 2000.f); }
    // How much a one-pole low-pass must smooth to turn the reference frequency down by `ratio`.
    static float smoothing(float ratio, float hz) {
        if (ratio >= 0.999f) return 0;
        ratio = std::max(ratio, 0.01f); float g = ratio * ratio, c = std::cos(2 * float(M_PI) * std::min(hz, 20000.f) / 48000);
        float a = g - 1, b = 2 * (1 - g * c), q = std::sqrt(std::max(0.f, b * b - 4 * a * a)); return std::clamp((-b + q) / (2 * a), 0.f, 0.98f);
    }
    void tune(const std::array<float, 17>& p) {
        if (ready && p == set) return;
        static const int LENGTHS[LINES] = {1087, 1283, 1447, 1663, 1847, 2053, 2239, 2437};
        if (!ready) { for (int i = 0; i < LINES; i++) line[i].assign(size_t(LENGTHS[i]), 0); for (auto& x : early) x.assign(1 << 15, 0); ready = true; }
        set = p; room = level(p[0]); float hz = p[10] > 0 ? p[10] : 5000, time = std::clamp(p[2], 0.1f, 20.f), hf = std::clamp(p[3], 0.1f, 2.f);
        in_damp = smoothing(level(p[1]), hz); refl = level(p[4]); late = level(p[6]); dry = level(p[16]);
        refl_delay = std::clamp(int(p[5] * 48000), 512, 7704); late_delay = refl_delay + int(std::clamp(p[7], 0.f, 0.1f) * 48000);
        static const float WHEN[2][7] = {{.1008f, .2269f, .4146f, .5841f, .7664f, .8047f, 0}, {.1152f, .2513f, .3871f, .6093f, .7402f, .8301f, 0}}; // (the second side's are a guess: only one was asked about)
        for (int c = 0; c < 2; c++) for (int t = 0; t < 7; t++) taps[c][t] = refl_delay + int(WHEN[c][t] * (std::clamp(p[7], 0.f, 0.1f) + .02574f) * 48000);
        for (int i = 0; i < LINES; i++) gain[i] = std::pow(10.f, -3.f * float(LENGTHS[i]) / (48000 * time));
        float mid = std::pow(10.f, -3.f * 1750 / (48000 * time)), high = std::pow(10.f, -3.f * 1750 / (48000 * time * hf)); damp = hf < 1 ? smoothing(high / mid, hz) : 0;
        feed_in = late * std::sqrt((1 - mid * mid) / (LINES / 2)) * std::pow(10.f, (5 - 2.67f * std::log2(time) - 8.15f * hf + .0005f * std::clamp(p[1], -10000.f, 0.f) + .01084f * std::clamp(p[0], -10000.f, 0.f)) / 20); // (the last was fitted to 18 of a real Vita's rooms, to within 1 dB) // so that all the energy that comes out adds up to the level asked for
    }
    void run(float* s, int n) {
        const int mask = int(early[0].size()) - 1; static const float LOUD[7] = {-.129f, -.2812f, -.0767f, -.4838f, -.3661f, -.4f, -.645f};
        for (int i = 0; i < n; i++, s += 2) {
            float x[2] = {s[0], s[1]}; for (int c = 0; c < 2; c++) in_low[c] = x[c] + (in_low[c] - x[c]) * in_damp;
            for (int c = 0; c < 2; c++) early[c][size_t(eat)] = in_low[c]; auto tap = [&](int c, int d) { return early[c][size_t((eat - d) & mask)]; };
            float out[2]{}; for (int c = 0; c < 2; c++) for (int t = 0; t < 7; t++) out[c] += tap(c, taps[c][t]) * LOUD[t] * refl;
            float v[LINES], sum = 0, feed = (tap(0, late_delay) + tap(1, late_delay)) * feed_in;
            for (int k = 0; k < LINES; k++) { float y = line[k][size_t(at[k])]; low[k] = y + (low[k] - y) * damp; v[k] = low[k] * gain[k]; sum += v[k]; }
            for (int k = 0; k < LINES; k++) { out[k & 1] += v[k]; line[k][size_t(at[k])] = v[k] - sum * (2.f / LINES) + (k & 2 ? -feed : feed); if (++at[k] >= int(line[k].size())) at[k] = 0; }
            eat = (eat + 1) & mask; for (int c = 0; c < 2; c++) s[c] = x[c] * dry + out[c] * room;
        }
    }
};

struct Module { u32 id = 0; bool locked = false; u32 callback = 0, user = 0, bypass = 0; };
struct Voice;
struct Patch { u32 handle = 0; Voice* from = nullptr; u32 output = 0, slot = 0; Voice* to = nullptr; u32 input = 0; float want[2][2]{}, now[2][2]{}; bool fresh = true; };
struct Rack;
struct Voice {
    u32 handle = 0, rack = 0; Kind kind = Other; int channels = 2; bool active = false, paused = false, key_off = false; u32 updates = 0, finished = 0, finished_user = 0;
    Module modules[MODULES]; Player player; Room room; Compressor squash; Echo echo[2]; Filter bands[4], filter; std::vector<std::vector<Patch*>> outputs; std::vector<Patch*> inputs;
    Grain sound{}; u64 made = 0; bool making = false;
    u32 params(u32 m) const { return handle + 0x40 + m * MODULE_ROOM; }
};
struct Rack { u32 handle = 0, system = 0, user = 0, release = 0; std::vector<std::unique_ptr<Voice>> voices; };
struct System { u32 handle = 0; int grain = 512; u64 count = 0; };
struct Call { u32 callback, info[7]; };
struct Ngs {
    std::map<u32, System> systems; std::map<u32, Rack> racks; std::map<u32, Voice*> voices; std::map<u32, std::unique_ptr<Patch>> patches;
    std::map<u32, std::deque<Call>> calls; u32 code = 0, infos = 0, next_info = 0, next_patch = 0x4E500001;
};
u32 player_of(const Voice& v) { for (u32 m = 0; m < MODULES; m++) if (v.modules[m].id == PCM_PARAMS || v.modules[m].id == ATRAC9_PARAMS) return m; return 0; } // which part makes the sound
Ngs& ngs(Env& e) { if (!e.ngs) e.ngs = std::make_shared<Ngs>(); return *std::static_pointer_cast<Ngs>(e.ngs); }
Voice* voice(Env& e, u32 h) { auto& v = ngs(e).voices; auto it = v.find(h); return it == v.end() ? nullptr : it->second; }
Patch* patch(Env& e, u32 h) { auto& v = ngs(e).patches; auto it = v.find(h); return it == v.end() ? nullptr : it->second.get(); }

void queue(Env& e, Voice& v, u32 module, u32 why, u32 why2, u32 at) {
    Module& m = v.modules[module]; if (m.callback) ngs(e).calls[K.current->uid].push_back({m.callback, {v.handle, v.rack, m.id, why, why2, at, m.user}});
}

void adpcm(const u8* f, int* h, float* out, int step) {
    int index = f[0] >> 4 | (f[1] & 0xF0), shift = f[0] & 15, flag = f[1] & 15; if (index > 127) index = 0;
    for (int i = 0; i < 28; i++) {
        int s = 0;
        if (flag < 7) { int n = f[2 + i / 2]; n = i & 1 ? n >> 4 : n & 15; s = i32(i16(u16(n << 12))) >> shift; i64 p = 0; for (int k = 0; k < 4; k++) p += i64(h[k]) * HEVAG[index][k]; s += int(p / 8192); }
        h[3] = h[2]; h[2] = h[1]; h[1] = h[0]; h[0] = s; out[i * step] = float(std::clamp(s, -32768, 32767)) / 32768;
    }
}

// Decodes a little more into `ready`. False when there's nothing left.
bool more(Env& e, Voice& v, u32 p, bool at9) {
    Player& s = v.player; const u32 stride = at9 ? 16 : 12;
    for (int tries = 0; tries < 64; tries++) {
        if (s.done || s.buffer < 0 || s.buffer > 3) { s.done = true; return false; }
        u32 b = p + 8 + u32(s.buffer) * stride, data = e.mem.read<u32>(b), bytes = e.mem.read<u32>(b + 4); int repeat = e.mem.read<i16>(b + 8), next = e.mem.read<i16>(b + 10);
        int channels = std::clamp<int>(e.mem.read<u8>(p + (at9 ? 88 : 76)), 1, 2); auto map = [&](int c) { return std::min<int>(e.mem.read<u8>(p + (at9 ? 89 : 77) + u32(c)) & 1, channels - 1); };
        int left = map(0), right = map(1); u32 piece = 0; int frames = 0; std::vector<float> in;
        if (data && at9) {
            if (!s.atrac.open(e.mem.read<u32>(p + 92))) { e.problem("sound: ATRAC9 with settings that aren't understood"); s.done = true; return false; }
            const u32 whole = u32(s.atrac.info.superframeSize), had = u32(s.carry.size()), rest = bytes - std::min(bytes, s.at); piece = whole - std::min(whole, had); if (piece && piece <= rest) {
                const int ch = s.atrac.info.channels, each = s.atrac.info.frameSamples; int n = s.atrac.info.framesInSuperframe; s.pcm.assign(size_t(n * each * ch), 0); const u8* from = e.mem.host(data + s.at, piece); u32 used = 0; if (had) { s.carry.insert(s.carry.end(), from, from + piece); from = s.carry.data(); }
                for (int k = 0; k < n; k++) { int took = 0; if (Atrac9Decode(s.atrac.h, from + used, &s.pcm[size_t(k * each * ch)], &took)) { e.problem("sound: some ATRAC9 couldn't be decoded"); s.atrac.close(); break; } // (start afresh: what it remembers may be wrong now)
                     used += u32(took); if (used >= whole) break; }
                s.carry.clear();
                frames = n * each; const bool last = rest < piece + whole && (rest == piece || next < 0); int skip = s.at || had ? 0 : e.mem.read<i16>(b + 12), drop = last ? e.mem.read<i16>(b + 14) : 0;
                skip = std::clamp(skip, 0, frames); drop = std::clamp(drop, 0, frames - skip); frames -= skip + drop; in.resize(size_t(frames) * 2);
                for (int i = 0; i < frames; i++) { const i16* q = &s.pcm[size_t((i + skip) * ch)]; in[size_t(i) * 2] = float(q[std::min(left, ch - 1)]) / 32768; in[size_t(i) * 2 + 1] = float(q[std::min(right, ch - 1)]) / 32768; }
            } else { if (rest && next >= 0 && s.loops >= repeat && repeat >= 0) { const u8* from = e.mem.host(data + s.at, rest); s.carry.insert(s.carry.end(), from, from + rest); s.eaten += rest; } else s.carry.clear(); piece = 0; }
        } else if (data) {
            bool packed = e.mem.read<u8>(p + 79) != 0; piece = std::min(packed ? 16u * u32(channels) : 128u * u32(channels), bytes - std::min(bytes, s.at)); if (packed && piece < 16 * u32(channels)) piece = 0;
            if (!packed) piece &= ~(2u * u32(channels) - 1);
            if (piece) {
                const u8* from = e.mem.host(data + s.at, piece); frames = packed ? 28 : int(piece) / (2 * channels); std::vector<float> raw(size_t(frames * channels));
                if (packed) for (int c = 0; c < channels; c++) adpcm(from + c * 16, s.history[c], &raw[size_t(c)], channels);
                else for (size_t i = 0; i < raw.size(); i++) { i16 x; std::memcpy(&x, from + i * 2, 2); raw[i] = float(x) / 32768; }
                in.resize(size_t(frames) * 2); for (int i = 0; i < frames; i++) { in[size_t(i) * 2] = raw[size_t(i * channels + left)]; in[size_t(i) * 2 + 1] = raw[size_t(i * channels + right)]; }
            }
        }
        if (piece) { s.at += piece; s.eaten += piece; s.ready.insert(s.ready.end(), in.begin(), in.end()); if (frames) return true; continue; }
        // The end of this buffer: play it again, or go on to the next.
        s.at = 0;
        if (data && bytes && (repeat < 0 || s.loops < repeat)) { s.loops++; continue; }
        s.loops = 0;
        if (next < 0 || !data || (!bytes && next == s.buffer)) { s.done = true; queue(e, v, player_of(v), 0, 0, 0); return false; } // (what the reasons are called isn't known: 0 is taken to be the end, and 1 a change of buffer)
        s.buffer = next; queue(e, v, player_of(v), 1, u32(next), data); return false; // the program will want to refill the last one before the next grain
    }
    return false;
}
void play(Env& e, Voice& v, int n) {
    const u32 part = player_of(v); Player& s = v.player; const bool at9 = v.modules[part].id == ATRAC9_PARAMS; u32 p = v.params(part); v.sound.fill(0);
    if (!at9 && v.modules[part].id != PCM_PARAMS) return;
    double step = double(e.mem.read<float>(p + (at9 ? 72 : 56))) * double(e.mem.read<float>(p + (at9 ? 76 : 60))) / 48000; if (!(step > 0) || step > 64) step = 1;
    // A buffer that runs out part-way through a grain is followed straight away by the next one, so they need to be filled ahead of time, as they are on the Vita.
    for (int i = 0; i < n; i++) {
        int guard = 0; while (!s.done && s.ready.size() / 2 - s.used < 2 && guard++ < 8) { if (s.used > 4096) { s.ready.erase(s.ready.begin(), s.ready.begin() + long(s.used * 2)); s.used = 0; } more(e, v, p, at9); }
        size_t left = s.ready.size() / 2 - s.used; if (!left) { if (s.done) { v.active = v.key_off = false; if (v.finished) ngs(e).calls[K.current->uid].push_back({v.finished, {v.handle, v.rack, 0, 0, 0, 0, v.finished_user}}); } break; }
        const float *a = &s.ready[s.used * 2], *b = left > 1 ? a + 2 : a; float f = float(s.phase);
        for (int c = 0; c < 2; c++) v.sound[size_t(i * 2 + c)] = a[c] + (b[c] - a[c]) * f;
        s.phase += step; size_t go = size_t(s.phase); s.phase -= double(go);
        while (go) { left = s.ready.size() / 2 - s.used; size_t k = std::min(go, left); s.used += k; go -= k; if (go && (s.done || !more(e, v, p, at9)) && s.used * 2 >= s.ready.size()) break; }
    }
}

u32 module_of(const Voice& v, u32 id) { for (u32 m = 0; m < MODULES; m++) if (v.modules[m].id == id) return v.modules[m].bypass == 2 ? ~0u : m; return ~0u; }
// A program can ask for a sound to begin in a later buffer, or part-way through one. (Where ATRAC9's settings say so isn't known.)
void begin(Env& e, Voice& v) {
    const u32 part = player_of(v), p = v.params(part); if (v.modules[part].id != PCM_PARAMS) return;
    const u32 buffer = e.mem.read<u8>(p + 81), from = e.mem.read<u32>(p + 72); if (buffer > 3) return;
    v.player.buffer = int(buffer); if (from < e.mem.read<u32>(p + 8 + buffer * 12 + 4)) v.player.at = from;
}
// Up to four points, each with a level and how long it takes to get to the next, then how long to fade once the key's let go.
void envelope(Env& e, Voice& v, u32 m, int n) {
    Player& s = v.player; const u32 p = v.params(m) + 8; const int points = std::clamp(e.mem.read<i32>(p + 52), 0, 4), from = e.mem.read<i32>(p + 56), to = e.mem.read<i32>(p + 60);
    auto ms = [&](int i) { return e.mem.read<u32>(p + u32(i) * 12); }; auto level = [&](int i) { return e.mem.read<float>(p + u32(i) * 12 + 4); };
    if (!points) return;
    const float out = float(std::min<u32>(e.mem.read<u32>(p + 48), 60000)) * 48;
    for (int i = 0; i < n; i++) {
        if (v.key_off) {
            if (s.fell_from < 0) s.fell_from = s.level;
            s.level = out > 0 ? s.fell_from * std::max(0.f, 1 - s.fell / out) : 0; s.fell++;
            if (s.level <= 0) { std::fill(v.sound.begin() + i * 2, v.sound.begin() + n * 2, 0.f); v.active = v.key_off = false; if (v.finished) ngs(e).calls[K.current->uid].push_back({v.finished, {v.handle, v.rack, 0, 0, 0, 0, v.finished_user}}); return; }
        } else {
            for (int guard = 0; s.point + 1 < points && guard < 8; guard++) { const float len = float(std::min<u32>(ms(s.point), 600000)) * 48; if (s.into < len) break; s.into -= len; s.point = to >= 0 && s.point + 1 >= to && from >= 0 && from < to ? from : s.point + 1; }
            const float a = level(s.point); if (s.point + 1 < points) { const float len = float(std::min<u32>(ms(s.point), 600000)) * 48; s.level = a + (level(s.point + 1) - a) * std::min(1.f, s.into / std::max(len, 1.f)); s.into++; } else s.level = a;
        }
        v.sound[size_t(i) * 2] *= s.level; v.sound[size_t(i) * 2 + 1] *= s.level;
    }
}

// Distortion, four bands of equaliser and a filter, whichever of them the voice has, in the order that they're in.
void colour(Env& e, Voice& v, Grain& s, int n) {
    for (u32 m = 0; m < MODULES; m++) {
        const u32 id = v.modules[m].id, p = v.params(m) + 8; if (v.modules[m].bypass == 2) continue;
        auto f = [&](u32 i) { return e.mem.read<float>(p + i * 4); };
        auto band = [&](Filter& b, u32 i) { const u32 kind = e.mem.read<u32>(p + i * 16); if (kind >= Filter::KINDS) e.problem("sound: a kind of filter that isn't known"); b.run(int(std::min<u32>(kind, Filter::KINDS)), f(i * 4 + 1), f(i * 4 + 2), f(i * 4 + 3), s.data(), n); };
        if (id == FILTER_PARAMS) band(v.filter, 0);
        else if (id == EQ_PARAMS) for (u32 i = 0; i < 4; i++) band(v.bands[i], i);
        else if (id == DISTORTION_PARAMS) { // how hard it's driven, something that's not known, where it's cut off, what's too quiet to let through, and how much of it and of the plain sound to mix
            const float drive = f(0), cut = std::fabs(f(2)), gate = f(3), wet = f(4), dry = f(5); if (wet == 0 && dry == 1) continue;
            if (f(1) != 0) e.problem("sound: part of distortion isn't done yet, so it's left out");
            for (int i = 0; i < n * 2; i++) { const float x = s[size_t(i)]; s[size_t(i)] = x * dry + (std::fabs(x) < gate ? 0 : std::clamp(x * drive, -cut, cut)) * wet; }
        }
    }
}
void make(Env& e, Voice& v, u64 count, int n) {
    if (v.made == count || v.making) return;
    v.making = true;
    if (!v.active || v.paused) v.sound.fill(0);
    else if (v.kind <= ScreamAtrac9) { play(e, v, n); v.player.made += u32(n); colour(e, v, v.sound, n); if (const u32 m = module_of(v, ENVELOPE_PARAMS); m != ~0u && v.active) envelope(e, v, m, n); }
    else {
        Grain sum{}, key{}; const u32 part = v.kind == Squash ? 1 : v.kind == SquashByAnother ? 2 : ~0u; const bool aside = v.kind == SquashByAnother && v.modules[1].bypass != 2;
        for (Patch* p : v.inputs) {
            make(e, *p->from, count, n); Grain& into = v.kind == SquashByAnother && p->input == 1 ? key : sum;  if (p->fresh) { std::memcpy(p->now, p->want, sizeof p->now); p->fresh = false; }
            float g[2][2], d[2][2]; for (int o = 0; o < 2; o++) for (int i = 0; i < 2; i++) { g[o][i] = p->now[o][i]; d[o][i] = (p->want[o][i] - g[o][i]) / float(n); p->now[o][i] = p->want[o][i]; }
            const float* s = p->from->sound.data(); const bool one = p->from->channels == 1;
            for (int i = 0; i < n; i++) { float a = s[i * 2], b = one ? 0 : s[i * 2 + 1]; for (int c = 0; c < 2; c++) into[size_t(i * 2 + c)] += a * g[0][c] + b * g[1][c]; for (int o = 0; o < 2; o++) for (int c = 0; c < 2; c++) g[o][c] += d[o][c]; }
        }
        if (v.kind == Reverb && v.modules[1].id == REVERB_PARAMS && v.modules[1].bypass != 2) {
            std::array<float, 17> q; for (u32 i = 0; i < 17; i++) q[i] = i == 11 || i == 12 ? 0 : e.mem.read<float>(v.params(1) + 8 + i * 4); // (those two are whole numbers: patterns of early echoes)
            v.room.tune(q); v.room.run(sum.data(), n);
        }
        if (part != ~0u && v.modules[part].id == COMPRESSOR_PARAMS && v.modules[part].bypass != 2) {
            const u32 q = v.params(part) + 8; auto f = [&](u32 i) { return e.mem.read<float>(q + i * 4); };
            v.squash.run({f(0), f(1), f(2), f(3), f(4), f(7), e.mem.read<u32>(q + 20) != 0, e.mem.read<u32>(q + 24) == 0}, sum.data(), aside ? key.data() : sum.data(), n);
        }
        // Echoes: 128 bytes for each channel, with how much of the plain sound, and how fast they waver, then four echoes of 28 bytes.
        if (v.kind == Other && v.modules[1].id == ECHO_PARAMS && v.modules[1].bypass != 2) for (u32 c = 0; c < 2; c++) {
            const u32 q = v.params(1) + 8 + c * 128; auto f = [&](u32 i) { return e.mem.read<float>(q + i * 4); }; Echo::Tap taps[4]; for (u32 k = 0; k < 4; k++) taps[k] = {f(2 + k * 7), f(3 + k * 7), f(4 + k * 7), e.mem.read<u32>(q + (5 + k * 7) * 4), f(6 + k * 7), f(7 + k * 7), f(8 + k * 7)};
            v.echo[c].run(taps, f(0), f(1), sum.data() + c, n);
        }
        if (v.kind == Equal || v.kind == Distort) colour(e, v, sum, n);
        v.sound = sum;
    }
    if (v.active && !v.paused) v.updates++;
    v.made = count; v.making = false;
}

u32 update(Env& e, u32 h) {
    Ngs& g = ngs(e); auto it = g.systems.find(h); if (it == g.systems.end()) return BAD_HANDLE;
    System& s = it->second; s.count++;
    for (auto& [u, r] : g.racks) if (r.system == h) for (auto& v : r.voices) if (v->kind == Master) make(e, *v, s.count, s.grain);
    for (auto& [u, r] : g.racks) if (r.system == h) for (auto& v : r.voices) make(e, *v, s.count, s.grain);
    for (auto r = g.racks.begin(); r != g.racks.end();) if (r->second.release) { g.calls[K.current->uid].push_back({r->second.release, {0, r->first, 0, 0, 0, 0, r->second.user}}); r = g.racks.erase(r); } else ++r;
    if (g.calls[K.current->uid].empty()) return 0;
    // The callbacks run here and now, on this thread, before the call returns:  loop: svc next; blx ip; b loop;  end: pop {r3, lr}; mov r0, #0; bx lr
    if (!g.code) {
        g.code = e.mem.allocate(0x1000, "sound callbacks"); if (!g.code) return NO_ASSETS;
        g.infos = g.code + 0x100; const u32 code[] = {0xEF000000 | SVC_NEXT, 0xE12FFF3C, 0xEAFFFFFC, 0xE8BD4008, 0xE3A00000, 0xE12FFF1E}; std::memcpy(e.mem.host(g.code, sizeof code), code, sizeof code); e.cpu.invalidate(g.code, sizeof code);
    }
    auto& r = e.cpu.regs(); r[13] -= 8; e.mem.write<u32>(r[13] + 4, r[14]); r[14] = g.code; return 0;
}
void next_call(Env& e) {
    Ngs& g = ngs(e); auto& q = g.calls[K.current->uid]; auto& r = e.cpu.regs();
    if (q.empty()) { r[12] = g.code + 12; return; }
    Call c = q.front(); q.pop_front(); u32 at = g.infos + (g.next_info++ & 63) * 32; for (u32 i = 0; i < 7; i++) e.mem.write<u32>(at + i * 4, c.info[i]);
    r[0] = at; r[12] = c.callback;
}

void unpatch(Env& e, Patch* p) {
    auto& in = p->to->inputs; in.erase(std::remove(in.begin(), in.end(), p), in.end()); p->from->outputs[p->output][p->slot] = nullptr; ngs(e).patches.erase(p->handle);
}
void unpatch_all(Env& e, Voice& v) { while (!v.inputs.empty()) unpatch(e, v.inputs.back()); for (auto& o : v.outputs) for (Patch*& p : o) if (p) unpatch(e, p); }
// For the log: a program that stops a long sound before its end, as when a speech is skipped.
void note_cut(Env& e, Voice& v) {
    if (!v.active || v.kind > ScreamAtrac9 || v.modules[player_of(v)].id != PCM_PARAMS) return;
    u32 p = v.params(player_of(v)), b = p + 8 + u32(v.player.buffer & 3) * 12, bytes = e.mem.read<u32>(b + 4); if (e.mem.read<i16>(b + 8) || !e.mem.read<u8>(p + 79) || bytes < 20000 || v.player.at >= bytes) return;
    const float each = 16.f * float(std::clamp<int>(e.mem.read<u8>(p + 76), 1, 2)) * e.mem.read<float>(p + 56) / 28; if (each > 0) logf(Log::Info, "sound: the program stopped one after %.1f of its %.1f seconds", double(float(v.player.at) / each), double(float(bytes) / each));
}
void stop(Voice& v) { v.active = v.paused = v.key_off = false; v.player.reset(); v.squash = {}; for (Echo& x : v.echo) x = {}; for (Filter& f : v.bands) f = {}; v.filter = {}; }

u32 rack_size(Env& e, u32 d) { return RACK_ROOM + e.mem.read<u32>(d + 4) * VOICE_ROOM; }
bool good_rack(Env& e, u32 d) { i32 n = e.mem.read<i32>(d + 4), c = e.mem.read<i32>(d + 8); return (e.mem.read<u32>(d) & 0xFFFF0000) == DEFINITION && n > 0 && n <= 256 && c >= 1 && c <= 2; }
u32 rack_init(Env& e, u32 system, u32 room, u32 d, Ptr<u32> out) {
    Ngs& g = ngs(e); if (!g.systems.count(system)) return BAD_HANDLE;
    if (!room || !d || !out || !good_rack(e, d)) return BAD_PARAM;
    u32 base = e.mem.read<u32>(room); if (!base || base & 7) return BAD_ALIGNMENT; // (Doki-Doki Universe hands over room that lies on 8)
    if (e.mem.read<u32>(room + 4) < rack_size(e, d)) return BAD_SIZE;
    Rack& r = g.racks[base]; r = {}; r.handle = base; r.system = system; r.user = e.mem.read<u32>(d + 20); std::memset(e.mem.host(base, rack_size(e, d)), 0, rack_size(e, d));
    Kind kind = Kind(e.mem.read<u32>(d) & 255); u32 slots = std::clamp<u32>(e.mem.read<u32>(d + 16), 0, 64), outputs = kind == Wave || kind == Atrac9 || kind == Scream || kind == ScreamAtrac9 ? 4 : kind == SimpleWave || kind == SimpleAtrac9 ? 2 : kind == Master ? 0 : 1;
    for (u32 i = 0, n = e.mem.read<u32>(d + 4); i < n; i++) {
        auto v = std::make_unique<Voice>(); v->handle = base + RACK_ROOM + i * VOICE_ROOM; v->rack = base; v->kind = kind; v->channels = e.mem.read<i32>(d + 8); v->outputs.assign(outputs, std::vector<Patch*>(slots, nullptr));
        g.voices[v->handle] = v.get(); r.voices.push_back(std::move(v));
    }
    out.write(e, base); return 0;
}
u32 rack_release(Env& e, u32 h, u32 callback) {
    Ngs& g = ngs(e); auto it = g.racks.find(h); if (it == g.racks.end()) return BAD_HANDLE;
    for (auto& v : it->second.voices) { stop(*v); unpatch_all(e, *v); g.voices.erase(v->handle); }
    if (callback) { it->second.voices.clear(); it->second.release = callback; } else g.racks.erase(it);
    return 0;
}
u32 join(Env& e, Ptr<u32> q, Ptr<u32> out) {
    Voice *a = voice(e, q.read(e)), *b = voice(e, q.read(e, 3)); if (!a || !b) return BAD_HANDLE;
    Ngs& g = ngs(e); if (g.racks[a->rack].system != g.racks[b->rack].system) return WRONG_SYSTEM;
    u32 o = q.read(e, 1), s = q.read(e, 2), in = q.read(e, 4); if (o >= a->outputs.size()) return BAD_PARAM;
    auto& slots = a->outputs[o]; if (s == ~0u) { for (s = 0; s < slots.size() && slots[s];) s++; } if (s >= slots.size() || slots[s]) return NO_PATCH;
    auto p = std::make_unique<Patch>(); p->handle = g.next_patch++; p->from = a; p->output = o; p->slot = s; p->to = b; p->input = in;
    slots[s] = p.get(); b->inputs.push_back(p.get()); out.write(e, p->handle); g.patches[p->handle] = std::move(p); return 0;
}
u32 params_size(u32 id) { return id == PCM_PARAMS ? 84 : id == ATRAC9_PARAMS ? 96 : id == REVERB_PARAMS ? 76 : id == ENVELOPE_PARAMS || id == EQ_PARAMS ? 72 : id == DISTORTION_PARAMS ? 32 : id == FILTER_PARAMS ? 24 : id == SEND_PARAMS ? 16 : id == COMPRESSOR_PARAMS ? 40 : id == ECHO_PARAMS ? 256 : MODULE_ROOM; }
void use_params(Env& e, Voice& v, u32 m, u32 id) {
    Module& x = v.modules[m]; if (x.id == (id & 0xFFFF)) return;
    x.id = id & 0xFFFF; u32 at = v.params(m); std::memset(e.mem.host(at, MODULE_ROOM), 0, MODULE_ROOM); e.mem.write<u32>(at, id); e.mem.write<u32>(at + 4, params_size(x.id));
    // What it starts with. (Not for the filters, which would all start by taking away nearly everything: whether a Vita really does that isn't known yet.)
    if (x.id != FILTER_PARAMS && x.id != EQ_PARAMS) for (auto& r : READY) if (r.id == x.id) { const u32 n = 8 + r.n * 4; for (u32 c = 0; c < (x.id == ECHO_PARAMS ? 2u : 1u); c++) { e.mem.write<u32>(at + c * n, 0x01010000 | r.id); e.mem.write<u32>(at + c * n + 4, n); std::memcpy(e.mem.host(at + c * n + 8, r.n * 4), r.words, r.n * 4); } break; }
    if (params_size(x.id) == MODULE_ROOM && x.id != ECHO_PARAMS) e.problem(fmt("sound: part %u of a voice has settings (%08x) that aren't done yet", m, id));
}
u32 lock(Env& e, u32 h, u32 m, u32 id, Ptr<u32> out) {
    Voice* v = voice(e, h); if (!v) return BAD_HANDLE;
    if (m >= MODULES || !out) return BAD_PARAM;
    Module& x = v->modules[m]; if (x.locked) return LOCKED;
    use_params(e, *v, m, id); x.locked = true; out.write(e, v->params(m)); out.write(e, params_size(x.id), 1); return 0;
}
// A list of settings: each says which part it's for, then has the settings themselves.
u32 set_block(Env& e, u32 h, u32 p, u32 size, Ptr<u32> errors) {
    Voice* v = voice(e, h); if (!v) return BAD_HANDLE;
    u32 bad = 0, r = 0;
    for (u32 end = p + size; p + 16 <= end;) {
        u32 m = e.mem.read<u32>(p), id = e.mem.read<u32>(p + 8), n = e.mem.read<u32>(p + 12); if (n < 8 || p + 8 + n > end) { bad++; r = BAD_SIZE; break; }
        if (m >= MODULES || n > MODULE_ROOM) { bad++; r = BAD_PARAM; } else { use_params(e, *v, m, id); std::memcpy(e.mem.host(v->params(m), n), e.mem.host(p + 8, n), n);
        }
        p += 8 + n;
    }
    if (errors) errors.write(e, bad);
    return r;
}
u32 preset(Env& e, Voice& v, u32 p) {
    for (u32 m = 0; m < MODULES; m++) { if (v.modules[m].locked) return LOCKED; v.modules[m].id = 0; v.modules[m].bypass = 0; }
    if (!p) return 0;
    if (u32 off = e.mem.read<u32>(p + 8)) set_block(e, v.handle, p + off, e.mem.read<u32>(p + 12), Ptr<u32>{0});
    if (u32 off = e.mem.read<u32>(p + 16)) for (u32 i = 0, n = std::min(e.mem.read<u32>(p + 20), MODULES); i < n; i++) if (u32 m = e.mem.read<u32>(p + off + i * 4); m < MODULES) v.modules[m].bypass = 2;
    return 0;
}
u32 state(Env& e, u32 h, u32 m, u32 out, u32 size) {
    Voice* v = voice(e, h); if (!v) return BAD_HANDLE;
    if (m >= MODULES || !out) return BAD_PARAM;
    u8* d = e.mem.host(out, size); std::memset(d, 0, size);
    if (v->kind == Master && m == 1) { // what's come out, ready to play
        System& s = ngs(e).systems[ngs(e).racks[v->rack].system]; u32 n = u32(s.grain * v->channels) * 2; if (size != n) return BAD_SIZE;
        for (int i = 0; i < s.grain; i++) for (int c = 0; c < v->channels; c++) { i16 x = i16(std::clamp(v->sound[size_t(i * 2 + c)] * 32768.f, -32768.f, 32767.f)); std::memcpy(d + (i * v->channels + c) * 2, &x, 2); }
        return 0;
    }
    if (v->kind <= ScreamAtrac9 && m == player_of(*v) && size >= 24) { // how far it's got: place in the buffer, which buffer, bytes used, samples made; and those two again, ever
        const Player& s = v->player; const u32 q[6] = {s.at, u32(std::max(s.buffer, 0)), s.eaten, s.made, s.made, s.eaten}; std::memcpy(d, q, 24); return 0;
    }
    if ((v->kind == Squash || v->kind == SquashByAnother) && v->modules[m].id == COMPRESSOR_PARAMS && size >= 16) { std::memcpy(d, v->squash.came, 8); std::memcpy(d + 8, v->squash.loudest, 8); return 0; } // how loud it was, left and right, and how loud it's been made
    e.problem(fmt("sound: a program asked how part %u of a voice is getting on, and was told nothing", m)); return 0;
}
}

void register_ngs(Hle& h) {
    const char* L = "SceNgs"; h.add_internal(SVC_NEXT, next_call);
    auto def = [&](const char* name, Kind k) {
        static const std::map<Kind, u32 (*)(Env&)> GIVE = {{Wave, +[](Env&) { return DEFINITION | Wave; }}, {Atrac9, +[](Env&) { return DEFINITION | Atrac9; }}, {SimpleWave, +[](Env&) { return DEFINITION | SimpleWave; }}, {SimpleAtrac9, +[](Env&) { return DEFINITION | SimpleAtrac9; }},
            {Mix, +[](Env&) { return DEFINITION | Mix; }}, {Master, +[](Env&) { return DEFINITION | Master; }}, {Reverb, +[](Env&) { return DEFINITION | Reverb; }}, {Other, +[](Env&) { return DEFINITION | Other; }}, {Squash, +[](Env&) { return DEFINITION | Squash; }}, {SquashByAnother, +[](Env&) { return DEFINITION | SquashByAnother; }}, {Equal, +[](Env&) { return DEFINITION | Equal; }}, {Distort, +[](Env&) { return DEFINITION | Distort; }}, {Scream, +[](Env&) { return DEFINITION | Scream; }}, {ScreamAtrac9, +[](Env&) { return DEFINITION | ScreamAtrac9; }}};
        h.add(L, name, GIVE.at(k));
    };
    def("sceNgsVoiceDefGetTemplate1", Wave); def("sceNgsVoiceDefGetAtrac9Voice", Atrac9); def("sceNgsVoiceDefGetSimpleVoice", SimpleWave); def("sceNgsVoiceDefGetSimpleAtrac9Voice", SimpleAtrac9); def("sceNgsVoiceDefGetScreamVoice", Scream); def("sceNgsVoiceDefGetScreamAtrac9Voice", ScreamAtrac9); def("sceNgsVoiceDefGetMixerBuss", Mix); def("sceNgsVoiceDefGetMasterBuss", Master); def("sceNgsVoiceDefGetReverbBuss", Reverb);
    def("sceNgsVoiceDefGetCompressorBuss", Squash); def("sceNgsVoiceDefGetCompressorSideChainBuss", SquashByAnother);
    def("sceNgsVoiceDefGetEqBuss", Equal); def("sceNgsVoiceDefGetDistortionBuss", Distort);
    def("sceNgsVoiceDefGetDelayBuss sceNgsVoiceDefGetEnvelopeBuss sceNgsVoiceDefGetPauserBuss sceNgsVoiceDefGetPitchShiftBuss", Other);
    h.add(L, "sceNgsSystemGetRequiredMemorySize", +[](Env&e, Ptr<u32> p, Ptr<u32> n) -> u32 { if (!p || !n) return BAD_PARAM; n.write(e, 0x1000); return 0; });
    h.add(L, "sceNgsSystemInit", +[](Env& e, u32 m, u32 size, Ptr<i32> p, Ptr<u32> out) -> u32 {
        if (!m || !p || !out) return BAD_PARAM;
        i32 racks = p.read(e), voices = p.read(e, 1), grain = p.read(e, 2); if (m & 15) return BAD_ALIGNMENT;
        if (size < 0x1000) return BAD_SIZE;
        if (racks < 1 || racks > 64 || voices < 1 || voices > 256 || grain < 64 || grain > MAX_GRAIN || grain & 63 || p.read(e, 3) != 48000) return BAD_PARAM;
        ngs(e).systems[m] = {m, grain, 0}; out.write(e, m); return 0; });
    h.add(L, "sceNgsSystemRelease", +[](Env& e, u32 s) -> u32 { for (auto& [u, r] : ngs(e).racks) if (r.system == s) return BAD_STATE; return ngs(e).systems.erase(s) ? 0u : u32(BAD_HANDLE); });
    h.add(L, "sceNgsSystemUpdate", update);
    h.add(L, "sceNgsSystemSetFlags sceNgsSystemLock sceNgsSystemUnlock sceNgsSystemSetParamErrorCallback", +[](Env& e, u32 s, u32) -> u32 { return ngs(e).systems.count(s) ? 0u : u32(BAD_HANDLE); });
    h.add(L, "sceNgsRackGetRequiredMemorySize", +[](Env& e, u32 s, u32 d, Ptr<u32> n) -> u32 { if (!ngs(e).systems.count(s)) return u32(BAD_HANDLE); if (!d || !n || !good_rack(e, d)) return BAD_PARAM; n.write(e, rack_size(e, d)); return 0; });
    h.add(L, "sceNgsRackInit", rack_init); h.add(L, "sceNgsRackRelease", rack_release);
    h.add(L, "sceNgsRackSetParamErrorCallback", +[](Env& e, u32 r, u32) -> u32 { return ngs(e).racks.count(r) ? 0u : u32(BAD_HANDLE); });
    h.add(L, "sceNgsRackGetVoiceHandle", +[](Env& e, u32 r, u32 i, Ptr<u32> out) -> u32 { auto it = ngs(e).racks.find(r); if (it == ngs(e).racks.end()) return BAD_HANDLE; if (i >= it->second.voices.size() || !out) return BAD_PARAM; out.write(e, it->second.voices[i]->handle); return 0; });
    h.add(L, "sceNgsPatchCreateRouting", join);
    h.add(L, "sceNgsPatchRemoveRouting", +[](Env& e, u32 p) -> u32 { Patch* x = patch(e, p); if (!x) return BAD_HANDLE; unpatch(e, x); return 0; });
    h.add(L, "sceNgsPatchGetInfo", +[](Env& e, u32 p, Ptr<u32> info, Ptr<u32> setup) -> u32 {
        Patch* x = patch(e, p); if (!x) return BAD_HANDLE;
        if (info) { info.write(e, u32(x->from->channels)); info.write(e, u32(x->to->channels), 1); for (u32 i = 0; i < 4; i++) e.mem.write<float>(info.addr + 8 + i * 4, x->want[i >> 1][i & 1]); }
        if (setup) { u32 v[5] = {x->from->handle, x->output, x->slot, x->to->handle, x->input}; for (u32 i = 0; i < 5; i++) setup.write(e, v[i], i); }
        return 0; });
    h.add(L, "sceNgsVoiceGetOutputPatch", +[](Env& e, u32 h, u32 o, u32 s, Ptr<u32> out) -> u32 { Voice* v = voice(e, h); if (!v) return BAD_HANDLE; if (!out || o >= v->outputs.size() || s >= v->outputs[o].size()) return BAD_PARAM; Patch* p = v->outputs[o][s]; out.write(e, p ? p->handle : 0); return 0; });
    h.add(L, "sceNgsVoicePatchSetVolumesMatrix", +[](Env& e, u32 p, Ptr<float> m) -> u32 { Patch* x = patch(e, p); if (!x) return BAD_HANDLE; if (!m) return BAD_PARAM; for (u32 i = 0; i < 4; i++) x->want[i >> 1][i & 1] = m.read(e, i); return 0; });
    h.add(L, "sceNgsVoicePatchSetVolumes", +[](Env& e, u32 p, u32 o, Ptr<float> m, u32 n) -> u32 { Patch* x = patch(e, p); if (!x) return BAD_HANDLE; if (!m || o > 1 || n > 2) return BAD_PARAM; for (u32 i = 0; i < n; i++) x->want[o][i] = m.read(e, i); return 0; });
    h.add(L, "sceNgsVoicePatchSetVolume", +[](Env& e, u32 p, u32 o, u32 i, float g) -> u32 { Patch* x = patch(e, p); if (!x) return BAD_HANDLE; if (o > 1 || i > 1) return BAD_PARAM; x->want[o][i] = g; return 0; });
    h.add(L, "sceNgsVoiceInit", +[](Env& e, u32 h, u32 p, u32 flags) -> u32 {
        Voice* v = voice(e, h); if (!v) return BAD_HANDLE;
        if (v->active) return BAD_STATE;
        stop(*v); v->updates = 0;
        if (flags & 1) unpatch_all(e, *v);
        if (flags & 4) { for (auto& m : v->modules) m.callback = 0; v->finished = 0; }
        return flags & 2 ? preset(e, *v, p) : 0; });
    h.add(L, "sceNgsVoicePlay", +[](Env& e, u32 h) -> u32 { Voice* v = voice(e, h); if (!v) return BAD_HANDLE; if (v->active) return BAD_STATE; v->player.reset(); begin(e, *v); v->active = true; v->updates = 0; return 0; });
    h.add(L, "sceNgsVoiceKill", +[](Env& e, u32 h) -> u32 { Voice* v = voice(e, h); if (!v) return BAD_HANDLE; note_cut(e, *v); stop(*v); return 0; });
    // A key that's let go fades as its envelope says. With none, it stops.
    h.add(L, "sceNgsVoiceKeyOff", +[](Env& e, u32 h) -> u32 { Voice* v = voice(e, h); if (!v) return BAD_HANDLE; if (!v->active) return BAD_STATE; v->key_off = true; if (v->kind <= ScreamAtrac9 && module_of(*v, ENVELOPE_PARAMS) == ~0u) v->player.done = true; return 0; });
    h.add(L, "sceNgsVoicePause", +[](Env& e, u32 h) -> u32 { Voice* v = voice(e, h); if (!v) return BAD_HANDLE; v->paused = true; return 0; });
    h.add(L, "sceNgsVoiceResume", +[](Env& e, u32 h) -> u32 { Voice* v = voice(e, h); if (!v) return BAD_HANDLE; v->paused = false; return 0; });
    h.add(L, "sceNgsVoiceGetInfo", +[](Env& e, u32 h, Ptr<u32> o) -> u32 {
        Voice* v = voice(e, h); if (!v) return BAD_HANDLE;
        if (!o) return BAD_PARAM;
        u32 q[6] = {(v->key_off ? 0x40u : v->active ? 1u : 0u) | (v->paused ? 0x20u : 0u), v->kind == Mix || v->kind == Master ? 2u : v->kind == Reverb || v->kind == Squash ? 3u : v->kind == SquashByAnother ? 4u : MODULES, v->kind <= ScreamAtrac9 ? 0u : 1u, u32(v->outputs.size()), v->outputs.empty() ? 0 : u32(v->outputs[0].size()), v->updates};
        for (u32 i = 0; i < 6; i++) o.write(e, q[i], i);
        return 0; });
    h.add(L, "sceNgsVoiceLockParams", lock);
    h.add(L, "sceNgsVoiceUnlockParams", +[](Env& e, u32 h, u32 m) -> u32 { Voice* v = voice(e, h); if (!v) return BAD_HANDLE; if (m >= MODULES) return BAD_PARAM; if (!v->modules[m].locked) return BAD_STATE; v->modules[m].locked = false; return 0; });
    h.add(L, "sceNgsVoiceSetParamsBlock", set_block);
    h.add(L, "sceNgsVoiceSetPreset", +[](Env& e, u32 h, u32 p) -> u32 { Voice* v = voice(e, h); return v ? preset(e, *v, p) : u32(BAD_HANDLE); });
    h.add(L, "sceNgsVoiceGetParamsOutOfRange", +[](Env& e, u32 h, u32, u32 out) -> u32 { if (!voice(e, h)) return BAD_HANDLE; static const char S[] = "No value was out of range\n"; std::memcpy(e.mem.host(out, sizeof S), S, sizeof S); return 0; });
    h.add(L, "sceNgsVoiceGetStateData", state);
    h.add(L, "sceNgsVoiceSetModuleCallback", +[](Env& e, u32 h, u32 m, u32 cb, u32 user) -> u32 { Voice* v = voice(e, h); if (!v) return BAD_HANDLE; if (m >= MODULES) return BAD_PARAM; v->modules[m].callback = cb; v->modules[m].user = user; return 0; });
    // Which bytes of an ATRAC9 sound hold these samples, and how many samples around them aren't wanted. The top bit of the start asks for a frame before it.
    // Ready-made settings: the same ones that a part starts with, and more for some.
    h.add(L, "sceNgsModuleGetNumPresets", +[](Env& e, u32 s, u32 id, Ptr<u32> n) -> u32 { if (!ngs(e).systems.count(s)) return BAD_HANDLE; if (!n) return BAD_PARAM; u32 k = 0; for (auto& r : READY) k += r.id == (id & 0xFFFF); n.write(e, k); return 0; });
    h.add(L, "sceNgsModuleGetPreset", +[](Env& e, u32 s, u32 id, u32 i, Ptr<u32> room) -> u32 {
        if (!ngs(e).systems.count(s)) return BAD_HANDLE;
        if (!room || !room.read(e)) return BAD_PARAM;
        for (auto& r : READY) if (r.id == (id & 0xFFFF) && !i--) { if (room.read(e, 1) < 8 + r.n * 4) return BAD_SIZE; const u32 at = room.read(e); e.mem.write<u32>(at, 0x01010000 | r.id); e.mem.write<u32>(at + 4, 8 + r.n * 4); std::memcpy(e.mem.host(at + 8, r.n * 4), r.words, r.n * 4); return 0; }
        return BAD_PARAM; });
    h.add(L, "sceNgsAT9GetSectionDetails", +[](Env& e, u32 start, i32 count, u32 config, Ptr<u32> out) -> u32 {
        if (!out) return BAD_PARAM;
        for (u32 i = 0; i < 4; i++) out.write(e, 0, i);
        static const u8 LOG[16] = {6, 6, 7, 7, 7, 8, 8, 8, 6, 6, 7, 7, 7, 8, 8, 8}; if (count < 0 || (config & 255) != 0xFE) return BAD_PARAM;
        const u32 each = 1u << LOG[config >> 12 & 15], frames = 1u << (config >> 27 & 3), bytes = ((config >> 16 & 255) << 3 | config >> 29) + 1;
        const u64 samples = u64(each) * frames, room = u64(bytes) * frames; u64 from = start & 0x7FFFFFFF; const u64 to = from + u32(count); if (start >> 31) from -= std::min<u64>(from, each);
        const u64 first = from / samples, last = (to + samples - 1) / samples;
        out.write(e, u32(first * room)); out.write(e, u32((std::max(last, first) - first) * room), 1); out.write(e, u32(from - first * samples) | u32(last > first ? last * samples - to : 0) << 16, 2); out.write(e, frames == 4, 3); return 0; });
    h.add(L, "sceNgsVoiceSetFinishedCallback", +[](Env& e, u32 h, u32 cb, u32 user) -> u32 { Voice* v = voice(e, h); if (!v) return BAD_HANDLE; v->finished = cb; v->finished_user = user; return 0; });
    h.add(L, "sceNgsVoiceBypassModule", +[](Env& e, u32 h, u32 m, u32 f) -> u32 { Voice* v = voice(e, h); if (!v) return BAD_HANDLE; if (m >= MODULES) return BAD_PARAM; v->modules[m].bypass = f; return 0; });
    h.add(L, "sceNgsVoiceGetModuleType", +[](Env& e, u32 h, u32 m, Ptr<u32> id) -> u32 {
        Voice* v = voice(e, h); if (!v) return BAD_HANDLE;
        if (m >= MODULES || !id) return BAD_PARAM;
        u32 x = v->modules[m].id; if (!x && v->kind > ScreamAtrac9) x = !m ? 0x5CE0 : v->kind == Reverb ? REVERB_PARAMS : v->kind == Squash ? COMPRESSOR_PARAMS : v->kind == Equal ? EQ_PARAMS : v->kind == Distort ? DISTORTION_PARAMS : 0; // (on a Vita, the first part of each effect is a mixer)
        if (!x && v->kind <= ScreamAtrac9 && !m) x = v->kind == Atrac9 || v->kind == SimpleAtrac9 || v->kind == ScreamAtrac9 ? ATRAC9_PARAMS : PCM_PARAMS;
        id.write(e, x); return 0; });
    h.add(L, "sceNgsVoiceGetModuleBypass", +[](Env& e, u32 h, u32 m, Ptr<u32> f) -> u32 { Voice* v = voice(e, h); if (!v) return BAD_HANDLE; if (m >= MODULES || !f) return BAD_PARAM; f.write(e, v->modules[m].bypass); return 0; });
}
