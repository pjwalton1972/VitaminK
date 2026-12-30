// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio.h"
#include <algorithm>

void Mixer::push(int port, const i16* pcm, u32 frames, u32 channels, u32 rate, float left, float right) {
    if (port < 0 || port >= PORTS || !frames) return;
    std::lock_guard g(lock_);
    auto& slot = ports_[size_t(port)];
    if (!slot) slot = std::make_unique<Port>();
    Port& p = *slot;
    p.block = u32(u64(frames) * RATE / rate);
    auto put = [&](float l, float r) {
        if (p.in - p.out >= SIZE) { lost_++; return; } // the host isn't keeping up: drop it
        float* d = &p.data[(p.in++ % SIZE) * 2]; d[0] = l * left; d[1] = r * right;
    };
    // `last` is the sample before this block.
    auto at = [&](i64 i, u32 c) { return i < 0 ? p.last[c] : float(pcm[u64(i) * channels + (channels > 1 ? c : 0)]) / 32768.f; };
    if (rate == RATE) for (i64 i = 0; i < i64(frames); i++) put(at(i, 0), at(i, 1));
    else { // straight lines between samples; position 0 is `last`, 1 is the block's first
        double t = p.phase, step = double(rate) / RATE;
        for (; t < frames; t += step) {
            i64 i = i64(t); float f = float(t - double(i)), l = at(i - 1, 0), r = at(i - 1, 1);
            put(l + (at(i, 0) - l) * f, r + (at(i, 1) - r) * f);
        }
        p.phase = t - frames;
    }
    for (u32 c = 0; c < 2; c++) p.last[c] = at(i64(frames) - 1, c);
}
void Mixer::pull(float* out, u32 frames) {
    std::fill(out, out + frames * 2, 0.f);
    std::lock_guard g(lock_);
    for (auto& slot : ports_) {
        if (!slot) continue;
        Port& p = *slot; u64 have = p.in - p.out;
        // After running dry, wait for a little to build up, so that it doesn't crackle.
        if (!p.playing) { if (have < 1024) continue; p.playing = true; }
        // The two clocks drift apart: if a backlog builds, skip some of it.
        u64 keep = std::max<u64>(2400, p.block * 2);
        if (have > keep + 7200) { lost_ += have - keep; p.out = p.in - keep; have = keep; }
        u32 n = u32(std::min<u64>(have, frames));
        for (u32 i = 0; i < n; i++, p.out++) { const float* s = &p.data[(p.out % SIZE) * 2]; out[i * 2] += s[0]; out[i * 2 + 1] += s[1]; }
        if (n < frames) { p.playing = false; dry_++; }
    }
    for (u32 i = 0; i < frames * 2; i++) out[i] = std::clamp(out[i], -1.f, 1.f);
}
std::pair<u32, u32> Mixer::trouble() { std::lock_guard g(lock_); return {std::exchange(dry_, 0), u32(std::exchange(lost_, 0) / (RATE / 1000))}; }
void Mixer::clear() { std::lock_guard g(lock_); for (auto& p : ports_) p.reset(); }
