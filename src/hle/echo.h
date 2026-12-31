// SPDX-License-Identifier: GPL-3.0-or-later
// Echoes: up to four, each some time after the sound, as loud as it's told, and feeding part of itself back in. Where
// everything is among its settings was read from how a game fills them in; what each of an echo's numbers means is a guess,
// apart from where its high notes are cut off. So are the ready-made ones: a Vita has six, but only their order's known.
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

struct Echo {
    struct Tap { float ms = 0, level = 0, back = 0, cut = 0; };
    std::vector<float> line; size_t at = 0; float low[4]{};
    void run(const Tap* taps, float dry, float wet, float* s, int n) { // every other one of `s`
        constexpr size_t ROOM = 1 << 17; // 2.7 seconds
        if (wet == 0 && line.empty()) { for (int i = 0; i < n; i++) s[i * 2] *= dry; return; }
        if (line.empty()) line.assign(ROOM, 0);
        size_t after[4]; float level[4], back[4], soft[4];
        for (int k = 0; k < 4; k++) {
            after[k] = size_t(std::clamp(taps[k].ms, 0.f, 2700.f) * 48); level[k] = after[k] ? std::clamp(taps[k].level, -4.f, 4.f) : 0; back[k] = after[k] ? std::clamp(taps[k].back, -.95f, .95f) : 0;
            soft[k] = taps[k].cut > 0 && taps[k].cut < 23000 ? std::exp(-2 * float(M_PI) * taps[k].cut / 48000) : 0;
        }
        for (int i = 0; i < n; i++) {
            float in = s[i * 2], out = 0, again = 0;
            for (int k = 0; k < 4; k++) if (after[k]) { float x = line[(at - after[k]) & (ROOM - 1)]; low[k] = x + (low[k] - x) * soft[k]; out += low[k] * level[k]; again += low[k] * back[k]; }
            line[at] = in + again; at = (at + 1) & (ROOM - 1); s[i * 2] = in * dry + out * wet;
        }
    }
};
// How much of the plain sound, how much of the echoes, and the echoes themselves
struct ReadyEcho { float dry, wet; Echo::Tap taps[2]; };
constexpr ReadyEcho READY_ECHOES[6] = {{1, .5f, {{120, .8f, .3f, 23500}}}, {1, .5f, {{300, .8f, .4f, 8000}}}, {1, .5f, {{190, .8f, .3f, 12000}}}, {1, .5f, {{250, .8f, .3f, 12000}}}, {1, .5f, {{375, .8f, .45f, 6000}}}, {1, .5f, {{500, .8f, .45f, 6000}}}};
// Rooms as I3DL2, which the reverb's settings follow, describes them: overall level, how much of it is high, seconds to die away, that for high notes,
// the first echoes' level and time, and the rest's level and time. Which the Vita has at each number isn't known.
constexpr float READY_ROOMS[][8] = {
    {-1000, -100, 1.49f, .83f, -2602, .007f, 200, .011f}, {-1000, -454, .40f, .83f, -1646, .002f, 53, .003f}, {-1000, -1200, 1.49f, .54f, -370, .007f, 1030, .011f}, {-1000, -300, 2.31f, .64f, -711, .012f, 83, .017f},
    {-1000, -476, 4.32f, .59f, -789, .020f, -289, .030f}, {-1000, -500, 3.92f, .70f, -1230, .020f, -2, .029f}, {-1000, 0, 2.91f, 1.30f, -602, .015f, -302, .022f}, {-1000, -698, 7.24f, .33f, -1166, .020f, 16, .030f},
    {-1000, -1000, 10.05f, .23f, -602, .020f, 198, .030f}, {-1000, -300, 1.49f, .59f, -1219, .007f, 441, .011f}, {-1000, -237, 2.70f, .79f, -1214, .013f, 395, .020f}, {-1000, -270, 1.49f, .86f, -1204, .007f, -4, .011f},
    {-1000, -3300, 1.49f, .54f, -2560, .162f, -613, .088f}, {-1000, -800, 1.49f, .67f, -2273, .007f, -2217, .011f}, {-1000, -2500, 1.49f, .21f, -2780, .300f, -2014, .100f}, {-1000, -4000, 1.49f, .10f, -449, .007f, 1700, .011f}};
