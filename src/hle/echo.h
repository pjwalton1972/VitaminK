// SPDX-License-Identifier: GPL-3.0-or-later
// Echoes: up to four, each some time after the sound, as loud as it's told, and feeding part of itself back in. That time can
// waver, which with short ones makes one voice sound like several. All as a real Vita does it, whose answers to tests/questions this was fitted to.
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

struct Echo {
    struct Tap { float ms = 0, level = 0, back = 0; unsigned filter = 0; float cut = 0, from = 0, ms_more = 0; }; // filter: 1 takes away what's above `cut`, 2 what's below it, 3 only shifts it; from: where in its wavering it starts, in degrees
    std::vector<float> line; size_t at = 0; float in_was[4]{}, out_was[4]{}; double turn = 0;
    // `hz`: how fast they waver
    void run(const Tap* taps, float dry, float hz, float* s, int n) { // every other one of `s`
        constexpr size_t ROOM = 1 << 17; // 2.7 seconds
        if (line.empty()) line.assign(ROOM, 0);
        float pole[4], start[4][2], level[4], back[4];
        for (int k = 0; k < 4; k++) {
            const float t = std::tan(float(M_PI) * std::clamp(taps[k].cut, 1.f, 23900.f) / 48000); pole[k] = (1 - t) / (1 + t);
            level[k] = std::clamp(taps[k].level, -4.f, 4.f); back[k] = std::clamp(taps[k].back, -.99f, .99f);
            // The sine and cosine that it starts from are sums of five and six terms, as the Vita's are: a little out, past half a turn
            const float x = std::clamp(taps[k].from, -360.f, 360.f) * float(M_PI) / 180, q = x * x;
            start[k][0] = x * (1 - q / 6 * (1 - q / 20 * (1 - q / 42 * (1 - q / 72)))); start[k][1] = 1 - q / 2 * (1 - q / 12 * (1 - q / 30 * (1 - q / 56 * (1 - q / 90))));
        }
        for (int i = 0; i < n; i++) {
            const float si = float(std::sin(turn)), co = float(std::cos(turn)); turn += 2 * M_PI * double(hz) / 48000; if (turn > 2 * M_PI) turn -= 2 * M_PI;
            float in = s[i * 2], out = 0, again = 0; line[at] = in;
            for (int k = 0; k < 4; k++) {
                if (level[k] == 0 && back[k] == 0) continue;
                const float after = std::clamp((taps[k].ms + taps[k].ms_more * (start[k][0] * co + start[k][1] * si)) * 48, 1.f, float(ROOM - 4)); const size_t whole = size_t(after); const float part = taps[k].ms_more == 0 ? 0 : after - float(whole);
                const float x = line[(at - whole) & (ROOM - 1)] * (1 - part) + line[(at - whole - 1) & (ROOM - 1)] * part, p = pole[k]; float y = x;
                if (taps[k].filter == 1) y = x * (1 - p) + out_was[k] * p; else if (taps[k].filter == 2) y = (x - in_was[k]) * (1 + p) / 2 + out_was[k] * p; else if (taps[k].filter == 3) y = in_was[k] - x * p + out_was[k] * p;
                in_was[k] = x; out_was[k] = y; out += y * level[k]; again += y * back[k];
            }
            line[at] = in + again; at = (at + 1) & (ROOM - 1); s[i * 2] = in * dry + out;
        }
    }
};
