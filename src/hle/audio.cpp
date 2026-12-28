// SPDX-License-Identifier: GPL-3.0-or-later
// SceAudio's output. Handing over a buffer waits until the one before it has
// finished: programs time themselves by it.
#include "hle.h"
#include <algorithm>
#define K e.kernel

struct AudioPort { bool open = false; u32 type = 0, len = 0, freq = 0, mode = 0; i32 vol[2] = {32768, 32768}; u64 ends = 0; };
static std::array<AudioPort, Mixer::PORTS> ports;
enum : u32 { NOT_OPENED = 0x80260001, BAD_PORT = 0x80260003, FULL = 0x80260005, BAD_SIZE = 0x80260006, BAD_FORMAT = 0x80260007, BAD_FREQ = 0x80260008, BAD_VOLUME = 0x80260009, BAD_TYPE = 0x8026000A, BAD_CONFIG = 0x8026000C };

static u32 check(u32 type, u32 len, u32 freq, u32 mode) {
    static const u32 rates[] = {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000};
    if (!len || len % 64 || len > 65472) return BAD_SIZE;
    if (mode > 1) return BAD_FORMAT;
    if (std::find(std::begin(rates), std::end(rates), freq) == std::end(rates) || (type == 0 && freq != 48000)) return BAD_FREQ;
    return 0;
}
static u32 open(Env&, u32 type, u32 len, u32 freq, u32 mode) {
    if (type > 2) return BAD_TYPE;
    if (u32 r = check(type, len, freq, mode)) return r;
    for (u32 i = 0; i < ports.size(); i++)
        if (!ports[i].open) { ports[i] = {}; auto& p = ports[i]; p.open = true; p.type = type; p.len = len; p.freq = freq; p.mode = mode; return i; }
    return FULL;
}
static AudioPort* port(u32 i) { return i < ports.size() && ports[i].open ? &ports[i] : nullptr; }
static u32 bad(u32 i) { return i < ports.size() ? NOT_OPENED : BAD_PORT; }

static u32 output(Env& e, u32 id, u32 buf) {
    AudioPort* p = port(id); if (!p) return bad(id);
    u64 now = K.now(), prev = std::max(p->ends, now);
    if (!buf) { if (p->ends > now) K.sleep_until(p->ends); return 0; } // nothing more: just wait for the end
    u32 ch = p->mode + 1;
    e.mixer.push(int(id), reinterpret_cast<const i16*>(e.mem.host(buf, p->len * ch * 2)), p->len, ch, p->freq, float(p->vol[0]) / 32768.f, float(p->vol[1]) / 32768.f);
    p->ends = prev + u64(p->len) * 1000000 / p->freq;
    if (prev > now) K.sleep_until(prev, 0);
    return 0;
}

void register_audio(Hle& h) {
    const char* A = "SceAudio"; ports = {};
    h.add(A, "sceAudioOutOpenPort", open);
    h.add(A, "sceAudioOutReleasePort", +[](Env&, u32 i) -> u32 { AudioPort* p = port(i); if (!p) return bad(i); p->open = false; return 0; });
    h.add(A, "sceAudioOutOutput", output);
    h.add(A, "sceAudioOutSetVolume", +[](Env& e, u32 i, u32 which, Ptr<i32> v) -> u32 {
        AudioPort* p = port(i); if (!p) return bad(i);
        for (u32 c = 0; c < 2; c++) if (which >> c & 1) { i32 x = v.read(e, c); if (x < 0 || x > 32768) return BAD_VOLUME; p->vol[c] = x; }
        return 0; });
    h.add(A, "sceAudioOutSetConfig", +[](Env&, u32 i, i32 len, i32 freq, i32 mode) -> u32 { // -1 leaves one as it is
        AudioPort* p = port(i); if (!p) return bad(i);
        u32 l = len < 0 ? p->len : u32(len), f = freq < 0 ? p->freq : u32(freq), m = mode < 0 ? p->mode : u32(mode);
        if (u32 r = check(p->type, l, f, m)) return r;
        p->len = l; p->freq = f; p->mode = m; return 0; });
    h.add(A, "sceAudioOutGetConfig", +[](Env&, u32 i, u32 what) -> u32 {
        AudioPort* p = port(i); if (!p) return bad(i);
        return what == 0 ? p->len : what == 1 ? p->freq : what == 2 ? p->mode : BAD_CONFIG; });
    h.add(A, "sceAudioOutGetRestSample", +[](Env& e, u32 i) -> u32 {
        AudioPort* p = port(i); if (!p) return bad(i);
        u64 n = K.now(); return p->ends > n ? u32((p->ends - n) * p->freq / 1000000) : 0; });
    h.add(A, "sceAudioOutGetAdopt", +[](Env&, u32) { return 1u; });
    h.add(A, "sceAudioOutSetAlcMode", +[](Env&, u32) { return 0u; });
    h.add(A, "sceAudioOutSetEffectType", +[](Env&, u32) { return 0u; });
}
