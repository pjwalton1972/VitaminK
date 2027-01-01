// SPDX-License-Identifier: GPL-3.0-or-later
// SceSas, a synthesiser of 32 voices that the Vita has from the PSP: compressed samples at any pitch, each with an envelope of the
// kind that the first two PlayStations have, and one of those machines' reverbs behind them all. Its functions are the PSP's without
// their first argument. How its parts work is public knowledge about those machines; the finer points (rounding, and how the reverb's
// two numbers change it) haven't been compared with a real Vita.
#include "hle.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace {
constexpr u32 VOICES = 32, ROOM = 0x10000, BAD_VOICE = 0x80420010, BAD_ADDRESS = 0x80420014, BAD_GRAIN = 0x80420001, NOT_READY = 0x80420100;
constexpr i64 TOP = 0x40000000; // as loud as an envelope goes
enum Curve { Up, Down, UpBent, DownCurved, UpCurved, Straight };
struct Envelope {
    enum Stage { Attack, Decay, Sustain, Release, Over } stage = Over;
    i64 height = 0; i64 rate[4]{0, 0, 0, 0}; Curve curve[4]{Up, Down, Down, Down}; i64 level = 0;
    void walk(Curve c, i64 r) {
        switch (c) {
        case Up: height += r; break; case Down: height -= r; break;
        case UpBent: height += height <= TOP / 4 * 3 ? r : r / 4; break;
        case DownCurved: height -= (height * r) >> 32; if (r) height--; break;
        case UpCurved: height += ((TOP - height) * r) >> 32; if (r) height++; break;
        case Straight: height = r; break;
        }
    }
    void step() {
        if (stage == Over) return;
        walk(curve[stage], rate[stage]); height = std::clamp<i64>(height, 0, TOP);
        if (stage == Attack) { if (height >= TOP) stage = height <= level ? Sustain : Decay; }
        else if (stage == Decay) { if (height <= level) { stage = Sustain; } }
        else if (stage == Release && height <= 0) stage = Over;
    }
    // From the two numbers that the PlayStations' sound chips take.
    void simple(u32 a, u32 b) {
        auto straight = [](u32 n) -> i64 { n &= 0x7F; return n == 0x7F ? 0 : std::max<i64>(((7 - i64(n & 3)) << 26) >> (n >> 2), 1); };
        auto curved = [](u32 n) -> i64 { return n ? i64(0x80000000u >> n) : 0x7FFFFFFF; };
        level = i64((a & 15) + 1) << 26; rate[Decay] = curved(a >> 4 & 15); curve[Decay] = DownCurved;
        rate[Attack] = straight(a >> 8); curve[Attack] = a & 0x8000 ? UpBent : Up;
        static const Curve HELD[] = {Up, Down, UpBent, DownCurved}; curve[Sustain] = HELD[b >> 14 & 3]; rate[Sustain] = curve[Sustain] == DownCurved ? curved(std::min(b >> 8 & 31, 31u)) : straight(b >> 6);
        const u32 n = b & 31; curve[Release] = b & 0x20 ? DownCurved : Down;
        rate[Release] = n == 31 ? 0 : b & 0x20 ? curved(n) : n == 30 ? 0x40000000 : n == 29 ? 1 : 0x10000000 >> n;
    }
};
struct Voice {
    u32 at = 0, size = 0; bool loop = false, pcm = false, on = false, paused = false; i32 pcm_loop = -1; i32 noise = -1; u32 random = 1;
    u32 pitch = 0x1000; i32 left = 0, right = 0, send_left = 0, send_right = 0; Envelope envelope;
    u32 block = 0, loop_block = 0, used = 28, part = 0; bool ending = false; i32 a = 0, b = 0, last = 0, now = 0; i16 samples[28]{};
    void begin() { on = at != 0 || noise >= 0; block = loop_block = part = 0; used = 28; ending = false; a = b = last = now = 0; envelope.stage = Envelope::Attack; envelope.height = 0; }
    void end() { on = false; envelope.stage = Envelope::Over; envelope.height = 0; }
    // 16 bytes make 28 samples: how they were squashed, a byte that says where to go round again, and the samples.
    bool more(Env& e) {
        if (pcm) {
            if (block >= size) { if (pcm_loop < 0 || u32(pcm_loop) >= size) return false; block = u32(pcm_loop); }
            const u32 n = std::min(size - block, 28u); used = 28 - n; std::memcpy(samples + used, e.mem.host(at + block * 2, n * 2), n * 2); block += n; return true;
        }
        if (ending || (block + 1) * 16 > size) return false;
        const u8* p = e.mem.host(at + block * 16, 16); const u32 how = p[0] >> 4, shift = p[0] & 15, flags = p[1];
        if (flags == 7) return false;
        static const i32 BY[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}}; const i32* k = BY[how > 4 ? 0 : how];
        for (u32 i = 0; i < 28; i++) {
            const i32 d = i32(i16(u16((p[2 + i / 2] >> (i & 1 ? 4 : 0) & 15) << 12))) >> shift; const i32 s = std::clamp(d + ((a * k[0] + b * k[1]) >> 6), -32768, 32767);
            samples[i] = i16(s); b = a; a = s;
        }
        used = 0; if (flags & 4) loop_block = block; block++;
        if (flags & 1) { if (flags & 2 && loop) block = loop_block; else ending = true; }
        return true;
    }
    bool advance(Env& e) { // to the next sample of the original
        if (used >= 28 && !more(e)) return false;
        last = now; now = samples[used++]; return true;
    }
};
// The PlayStation's reverb, which runs at half the speed of the rest. Delays are in units of four samples.
struct Reverb {
    struct Kind { u32 size; u16 v[32]; };
    i32 type = -1; u32 delay = 0, feedback = 0; i32 left = 0, right = 0; std::vector<i16> room; u32 head = 0; bool odd = false; i32 in[2]{}, out[2]{}, before[2]{};
    i32 at[32]{}; bool ready = false;
    enum { dAPF1, dAPF2, vIIR, vCOMB1, vCOMB2, vCOMB3, vCOMB4, vWALL, vAPF1, vAPF2, mLSAME, mRSAME, mLCOMB1, mRCOMB1, mLCOMB2, mRCOMB2, dLSAME, dRSAME, mLDIFF, mRDIFF, mLCOMB3, mRCOMB3, mLCOMB4, mRCOMB4, dLDIFF, dRDIFF, mLAPF1, mRAPF1, mLAPF2, mRAPF2, vLIN, vRIN };
    static const Kind KINDS[9];
    void set(i32 t) { type = t; prepare(); }
    void prepare() {
        ready = false; if (type < 0 || type > 8) return;
        const Kind& k = KINDS[type]; const bool tap = type == 6 || type == 7; // an echo, and a single delay, which the two numbers are for
        auto volume = [](u32 i) { return (i >= vIIR && i <= vAPF2) || i >= vLIN; };
        for (u32 i = 0; i < 32; i++) { at[i] = volume(i) ? i32(i16(k.v[i])) : i32(k.v[i]) * 4; if (tap && !volume(i) && i >= mLSAME) at[i] = std::max(i32(i64(at[i]) * (std::min(delay, 127u) + 1) / 128), 4); }
        if (type == 6) at[vWALL] = -i32(std::min(feedback, 127u) * 0x102);
        room.assign(k.size / 2, 0); head = 0; in[0] = in[1] = out[0] = out[1] = before[0] = before[1] = 0; odd = false; ready = true;
    }
    i32 get(i32 o) const { const i32 n = i32(room.size()); i32 i = (i32(head) + o) % n; if (i < 0) i += n; return room[size_t(i)]; }
    void put(i32 o, i32 v) { const i32 n = i32(room.size()); i32 i = (i32(head) + o) % n; if (i < 0) i += n; room[size_t(i)] = i16(std::clamp(v, -32768, 32767)); }
    static i32 mul(i32 a, i32 b) { return (a * b) >> 15; }
    void turn(i32 l, i32 r) {
        const i32* m = at; l = mul(std::clamp(l, -32768, 32767), m[vLIN]); r = mul(std::clamp(r, -32768, 32767), m[vRIN]);
        auto bounce = [&](i32 v, u32 from, u32 to) { const i32 old = get(m[to] - 1); put(m[to], mul(std::clamp(v + mul(get(m[from]), m[vWALL]) - old, -32768, 32767), m[vIIR]) + old); };
        bounce(l, dLSAME, mLSAME); bounce(r, dRSAME, mRSAME); bounce(l, dRDIFF, mLDIFF); bounce(r, dLDIFF, mRDIFF);
        auto side = [&](u32 c1, u32 c2, u32 c3, u32 c4, u32 a1, u32 a2) {
            i32 v = std::clamp(mul(get(m[c1]), m[vCOMB1]) + mul(get(m[c2]), m[vCOMB2]) + mul(get(m[c3]), m[vCOMB3]) + mul(get(m[c4]), m[vCOMB4]), -32768, 32767);
            for (auto [a, d, k] : {std::array<i32, 3>{m[a1], m[dAPF1], m[vAPF1]}, std::array<i32, 3>{m[a2], m[dAPF2], m[vAPF2]}}) { const i32 was = get(a - d); v = std::clamp(v - mul(was, k), -32768, 32767); put(a, v); v = std::clamp(mul(v, k) + was, -32768, 32767); }
            return v; };
        before[0] = out[0]; before[1] = out[1];
        out[0] = side(mLCOMB1, mLCOMB2, mLCOMB3, mLCOMB4, mLAPF1, mLAPF2); out[1] = side(mRCOMB1, mRCOMB2, mRCOMB3, mRCOMB4, mRAPF1, mRAPF2);
        if (++head >= room.size()) head = 0;
    }
    void pass(i32 l, i32 r, i32& x, i32& y) { // one sample in, one out
        if (!ready) { x = y = 0; return; }
        if (!odd) { in[0] = l; in[1] = r; x = (before[0] + out[0]) / 2; y = (before[1] + out[1]) / 2; } else { x = out[0]; y = out[1]; turn((in[0] + l) / 2, (in[1] + r) / 2); }
        odd = !odd; x = (x * left) >> 12; y = (y * right) >> 12;
    }
};
// As the PlayStation's own library has them, in the order of its registers (see the names above).
const Reverb::Kind Reverb::KINDS[9] = {
    {0x26C0, {0x007D, 0x005B, 0x6D80, 0x54B8, 0xBED0, 0, 0, 0xBA80, 0x5800, 0x5300, 0x04D6, 0x0333, 0x03F0, 0x0227, 0x0374, 0x01EF, 0x0334, 0x01B5, 0, 0, 0, 0, 0, 0, 0, 0, 0x01B4, 0x0136, 0x00B8, 0x005C, 0x8000, 0x8000}}, // a room
    {0x1F40, {0x0033, 0x0025, 0x70F0, 0x4FA8, 0xBCE0, 0x4410, 0xC0F0, 0x9C00, 0x5280, 0x4EC0, 0x03E4, 0x031B, 0x03A4, 0x02AF, 0x0372, 0x0266, 0x031C, 0x025D, 0x025C, 0x018E, 0x022F, 0x0135, 0x01D2, 0x00B7, 0x018F, 0x00B5, 0x00B4, 0x0080, 0x004C, 0x0026, 0x8000, 0x8000}}, // studios, small to large
    {0x4840, {0x00B1, 0x007F, 0x70F0, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0xB4C0, 0x5280, 0x4EC0, 0x0904, 0x076B, 0x0824, 0x065F, 0x07A2, 0x0616, 0x076C, 0x05ED, 0x05EC, 0x042E, 0x050F, 0x0305, 0x0462, 0x02B7, 0x042F, 0x0265, 0x0264, 0x01B2, 0x0100, 0x0080, 0x8000, 0x8000}},
    {0x6FE0, {0x00E3, 0x00A9, 0x6F60, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0xA680, 0x5680, 0x52C0, 0x0DFB, 0x0B58, 0x0D09, 0x0A3C, 0x0BD9, 0x0973, 0x0B59, 0x08DA, 0x08D9, 0x05E9, 0x07EC, 0x04B0, 0x06EF, 0x03D2, 0x05EA, 0x031D, 0x031C, 0x0238, 0x0154, 0x00AA, 0x8000, 0x8000}},
    {0xADE0, {0x01A5, 0x0139, 0x6000, 0x5000, 0x4C00, 0xB800, 0xBC00, 0xC000, 0x6000, 0x5C00, 0x15BA, 0x11BB, 0x14C2, 0x10BD, 0x11BC, 0x0DC1, 0x11C0, 0x0DC3, 0x0DC0, 0x09C1, 0x0BC4, 0x07C1, 0x0A00, 0x06CD, 0x09C2, 0x05C1, 0x05C0, 0x041A, 0x0274, 0x013A, 0x8000, 0x8000}}, // a hall
    {0xF6C0, {0x033D, 0x0231, 0x7E00, 0x5000, 0xB400, 0xB000, 0x4C00, 0xB000, 0x6000, 0x5400, 0x1ED6, 0x1A31, 0x1D14, 0x183B, 0x1BC2, 0x16B2, 0x1A32, 0x15EF, 0x15EE, 0x1055, 0x1334, 0x0F2D, 0x11F6, 0x0C5D, 0x1056, 0x0AE1, 0x0AE0, 0x07A2, 0x0464, 0x0232, 0x8000, 0x8000}}, // space
    {0x18040, {0x0001, 0x0001, 0x7FFF, 0x7FFF, 0, 0, 0, 0x8100, 0, 0, 0x1FFF, 0x0FFF, 0x1005, 0x0005, 0, 0, 0x1005, 0x0005, 0, 0, 0, 0, 0, 0, 0, 0, 0x1004, 0x1002, 0x0004, 0x0002, 0x8000, 0x8000}}, // an echo
    {0x18040, {0x0001, 0x0001, 0x7FFF, 0x7FFF, 0, 0, 0, 0, 0, 0, 0x1FFF, 0x0FFF, 0x1005, 0x0005, 0, 0, 0x1005, 0x0005, 0, 0, 0, 0, 0, 0, 0, 0, 0x1004, 0x1002, 0x0004, 0x0002, 0x8000, 0x8000}}, // one delay
    {0x3C00, {0x0017, 0x0013, 0x70F0, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0x8500, 0x5F80, 0x54C0, 0x0371, 0x02AF, 0x02E5, 0x01DF, 0x02B0, 0x01D7, 0x0358, 0x026A, 0x01D6, 0x011E, 0x012D, 0x00B1, 0x011F, 0x0059, 0x01A0, 0x00E3, 0x0058, 0x0040, 0x0028, 0x0014, 0x8000, 0x8000}}, // a pipe
};
struct Sas { u32 room = 0, size = 0, grain = 256, mode = 0; bool dry = true, wet = false, up = false; Voice voice[VOICES]; Reverb reverb; i32 peak[3]{}; };
Sas& sas(Env& e) { if (!e.sas) e.sas = std::make_shared<Sas>(); return *std::static_pointer_cast<Sas>(e.sas); }
// One that's up, and a voice in it
#define VOICE(v) Sas& s = sas(e); if (!s.up) return NOT_READY; if (v >= VOICES) return BAD_VOICE; Voice& x = s.voice[v]

u32 init(Env& e, u32 grain, u32 room, u32 size) {
    if (!room || size < ROOM) return BAD_ADDRESS;
    if (!grain || grain > 2048 || grain & 31) return BAD_GRAIN;
    Sas& s = sas(e); s = {}; s.room = room; s.size = size; s.grain = grain; s.up = true; return 0;
}
u32 core(Env& e, u32 out, bool mix, i32 left, i32 right) {
    Sas& s = sas(e); if (!s.up) return NOT_READY; if (!out) return BAD_ADDRESS;
    const u32 n = s.grain; std::vector<i32> dry(n * 2), wet(n * 2);
    for (Voice& v : s.voice) {
        if (!v.on || v.paused) continue;
        for (u32 i = 0; i < n; i++) {
            i32 raw;
            if (v.noise >= 0) { v.random = v.random >> 1 ^ (v.random & 1 ? 0xB400u : 0); raw = i16(v.random); }
            else {
                for (v.part += v.pitch; v.part >= 0x1000; v.part -= 0x1000) if (!v.advance(e)) { v.end(); break; }
                if (!v.on) break;
                raw = v.last + ((v.now - v.last) * i32(v.part) >> 12);
            }
            v.envelope.step(); if (v.envelope.stage == Envelope::Over) { v.end(); break; }
            raw = i32(i64(raw) * ((v.envelope.height + 0x4000) >> 15) >> 15);
            dry[i * 2] += raw * v.left >> 12; dry[i * 2 + 1] += raw * v.right >> 12; wet[i * 2] += raw * v.send_left >> 12; wet[i * 2 + 1] += raw * v.send_right >> 12;
        }
    }
    for (i32& p : s.peak) p = 0;
    i16* o = reinterpret_cast<i16*>(e.mem.host(out, n * 4));
    for (u32 i = 0; i < n; i++) {
        i32 x = 0, y = 0; if (s.reverb.ready) s.reverb.pass(wet[i * 2], wet[i * 2 + 1], x, y); if (!s.wet) x = y = 0;
        s.peak[0] = std::max({s.peak[0], std::abs(dry[i * 2]), std::abs(dry[i * 2 + 1])}); s.peak[1] = std::max({s.peak[1], std::abs(x), std::abs(y)});
        i32 l = (s.dry ? dry[i * 2] : 0) + x, r = (s.dry ? dry[i * 2 + 1] : 0) + y; if (mix) { l += o[i * 2] * left >> 12; r += o[i * 2 + 1] * right >> 12; }
        s.peak[2] = std::max({s.peak[2], std::abs(l), std::abs(r)}); o[i * 2] = i16(std::clamp(l, -32768, 32767)); o[i * 2 + 1] = i16(std::clamp(r, -32768, 32767));
    }
    return 0;
}
template <int N> u32 peak(Env& e) { return u32(sas(e).peak[N]); }
}

void register_sas(Hle& h) {
    const char* S = "SceSas";
    h.add(S, "sceSasGetNeededMemorySize", +[](Env& e, u32, Ptr<u32> n) -> u32 { if (!n) return BAD_ADDRESS; n.write(e, ROOM); return 0; });
    h.add(S, "sceSasInit", +[](Env& e, u32, u32 room, u32 size) { return init(e, 256, room, size); });
    h.add(S, "sceSasInitWithGrain", +[](Env& e, u32, u32 grain, u32 room, u32 size) { return init(e, grain, room, size); });
    h.add(S, "sceSasExit", +[](Env& e, Ptr<u32> room, Ptr<u32> size) -> u32 { Sas& s = sas(e); if (!s.up) return NOT_READY; if (room) room.write(e, s.room); if (size) size.write(e, s.size); s = {}; return 0; });
    h.add(S, "sceSasCore", +[](Env& e, u32 out) { return core(e, out, false, 0, 0); }); h.add(S, "sceSasCoreWithMix", +[](Env& e, u32 out, i32 l, i32 r) { return core(e, out, true, l, r); });
    h.add(S, "sceSasSetGrain", +[](Env& e, u32 n) -> u32 { if (!n || n > 2048 || n & 31) return BAD_GRAIN; sas(e).grain = n; return 0; }); h.add(S, "sceSasGetGrain", +[](Env& e) { return sas(e).grain; });
    h.add(S, "sceSasSetOutputmode", +[](Env& e, u32 m) { sas(e).mode = m; return 0u; }); h.add(S, "sceSasGetOutputmode", +[](Env& e) { return sas(e).mode; });
    h.add(S, "sceSasSetVoice", +[](Env& e, u32 v, u32 at, u32 n, u32 loop) -> u32 { VOICE(v); if (!at || !n) return BAD_ADDRESS; x.at = at; x.size = n & ~15u; x.loop = loop != 0; x.pcm = false; x.noise = -1; x.block = x.loop_block = 0; x.ending = false; return 0; });
    h.add(S, "sceSasSetVoicePCM", +[](Env& e, u32 v, u32 at, u32 n, i32 loop) -> u32 { VOICE(v); if (!at || !n) return BAD_ADDRESS; x.at = at; x.size = n; x.pcm_loop = loop; x.pcm = true; x.noise = -1; x.block = 0; return 0; });
    h.add(S, "sceSasSetNoise", +[](Env& e, u32 v, u32 k) -> u32 { VOICE(v); x.noise = i32(k & 63); return 0; });
    h.add(S, "sceSasSetPitch", +[](Env& e, u32 v, u32 p) -> u32 { VOICE(v); x.pitch = std::min(p, 0x4000u); return 0; });
    h.add(S, "sceSasSetVolume", +[](Env& e, u32 v, i32 l, i32 r, i32 a, i32 b) -> u32 { VOICE(v); auto c = [](i32 n) { return std::clamp(n, -0x1000, 0x1000); }; x.left = c(l); x.right = c(r); x.send_left = c(a); x.send_right = c(b); return 0; });
    h.add(S, "sceSasSetSimpleADSR", +[](Env& e, u32 v, u32 a, u32 b) -> u32 { VOICE(v); x.envelope.simple(a & 0xFFFF, b & 0xFFFF); return 0; });
    h.add(S, "sceSasSetADSR", +[](Env& e, u32 v, u32 which, u32 a, u32 d, u32 s1, u32 r) -> u32 { VOICE(v); const u32 n[] = {a, d, s1, r}; for (u32 i = 0; i < 4; i++) if (which >> i & 1) x.envelope.rate[i] = n[i] & 0x7FFFFFFF; return 0; });
    h.add(S, "sceSasSetADSRmode", +[](Env& e, u32 v, u32 which, u32 a, u32 d, u32 s1, u32 r) -> u32 { VOICE(v); const u32 n[] = {a, d, s1, r}; for (u32 i = 0; i < 4; i++) if (which >> i & 1 && n[i] < 6) x.envelope.curve[i] = Curve(n[i]); return 0; });
    h.add(S, "sceSasSetSL", +[](Env& e, u32 v, u32 n) -> u32 { VOICE(v); x.envelope.level = std::min<i64>(n, TOP); return 0; });
    h.add(S, "sceSasSetKeyOn", +[](Env& e, u32 v) -> u32 { VOICE(v); x.begin(); return 0; });
    h.add(S, "sceSasSetKeyOff", +[](Env& e, u32 v) -> u32 { VOICE(v); if (x.on) x.envelope.stage = Envelope::Release; return 0; });
    h.add(S, "sceSasSetPause", +[](Env& e, u32 v, u32 on) -> u32 { VOICE(v); x.paused = on != 0; return 0; }); h.add(S, "sceSasGetPauseState", +[](Env& e, u32 v) -> u32 { VOICE(v); return x.paused; });
    h.add(S, "sceSasGetEndState", +[](Env& e, u32 v) -> u32 { VOICE(v); return !x.on; }); h.add(S, "sceSasGetEnvelope", +[](Env& e, u32 v) -> u32 { VOICE(v); return u32(x.envelope.height); });
    h.add(S, "sceSasSetDistortion", +[](Env&, u32, u32) { return 0u; });
    h.add(S, "sceSasSetEffect", +[](Env& e, u32 dry, u32 wet) { Sas& s = sas(e); s.dry = dry != 0; s.wet = wet != 0; return 0u; });
    h.add(S, "sceSasSetEffectType", +[](Env& e, i32 t) -> u32 { if (t < -1 || t > 8) return 0x80420020; sas(e).reverb.set(t); return 0; });
    h.add(S, "sceSasSetEffectParam", +[](Env& e, u32 delay, u32 feedback) { Reverb& r = sas(e).reverb; if (r.delay != delay || r.feedback != feedback) { r.delay = delay; r.feedback = feedback; if (r.type == 6 || r.type == 7) r.prepare(); } return 0u; });
    h.add(S, "sceSasSetEffectVolume", +[](Env& e, i32 l, i32 r) { Reverb& x = sas(e).reverb; x.left = std::clamp(l, -0x1000, 0x1000); x.right = std::clamp(r, -0x1000, 0x1000); return 0u; });
    h.add(S, "sceSasGetDryPeak", peak<0>); h.add(S, "sceSasGetWetPeak", peak<1>); h.add(S, "sceSasGetPreMasterPeak", peak<2>);
}
