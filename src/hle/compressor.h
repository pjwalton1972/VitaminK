// SPDX-License-Identifier: GPL-3.0-or-later
// Turns loud passages down, so that what's quiet can be heard beside them. How its settings are laid out was read from how a game fills them in.
#pragma once
#include <algorithm>
#include <cmath>

struct Compressor {
    struct Settings { float slope = 1, threshold = 0, attack = 0.001f, release = 0.001f, gain = 0, knee = 0; bool linked = true, peak = false; }; // slope: 1 / ratio; levels in dB, times in seconds
    float loudest[2]{}, came[2]{};                        // the highest that went out last time, and that came in
    float level[2]{}, down[2]{};                          // the average power, and how many dB it's turned down by
    // `key` is what's listened to: the sound itself, or another that should push it down.
    void run(const Settings& s, float* sound, const float* key, int n) {
        auto pull = [](float t) { return 1 - std::exp(-1 / (std::max(t, 0.0001f) * 48000)); };
        const float up = pull(s.attack), back = pull(s.release), mean = pull(0.005f), made = std::pow(10.f, std::clamp(s.gain, -90.f, 24.f) / 20), slope = 1 - std::clamp(s.slope, 0.f, 100.f), knee = std::max(s.knee, 0.f);
        loudest[0] = loudest[1] = came[0] = came[1] = 0;
        for (int i = 0; i < n; i++) {
            float in[2]; for (int c = 0; c < 2; c++) came[c] = std::max(came[c], std::fabs(sound[i * 2 + c])); for (int c = 0; c < 2; c++) { const float x = std::fabs(key[i * 2 + c]); if (s.peak) in[c] = x * x; else { level[c] += (x * x - level[c]) * mean; in[c] = level[c]; } }
            if (s.linked) in[0] = in[1] = std::max(in[0], in[1]);
            for (int c = 0; c < 2; c++) {
                const float over = 10 * std::log10(in[c] + 1e-12f) - s.threshold; float want = 0;
                if (2 * over > knee) want = over * slope; else if (2 * over > -knee) want = slope * (over + knee / 2) * (over + knee / 2) / (2 * knee);
                down[c] += (want - down[c]) * (std::fabs(want) > std::fabs(down[c]) ? up : back);
                sound[i * 2 + c] *= std::pow(10.f, -down[c] / 20) * made; loudest[c] = std::max(loudest[c], std::fabs(sound[i * 2 + c]));
            }
        }
    }
};
