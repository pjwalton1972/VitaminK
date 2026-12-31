// SPDX-License-Identifier: GPL-3.0-or-later
// audio equalizer biquad filter coefficients". The numbers of the kinds, and that gains are in decibels, come from what a program's own sound code asks for.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>

struct Filter {
    enum Kind { Off, LowPass, HighPass, BandPassPeak, BandPass, Notch, Peak, HighShelf, LowShelf, LowPassOne, HighPassOne, AllPass, KINDS };
    std::array<double, 5> now{1, 0, 0, 0, 0}, set{}; double x[2][2]{}, y[2][2]{}; bool resting = true; // b0 b1 b2 a1 a2; what went in and came out lately

    static std::array<double, 5> shape(int kind, double hz, double q, double db) {
        if (kind <= Off || kind >= KINDS) return {1, 0, 0, 0, 0};
        const double w = 2 * M_PI * std::clamp(hz, 10.0, 23000.0) / 48000, c = std::cos(w), s = std::sin(w), al = s / (2 * std::clamp(q, 0.05, 100.0)), A = std::pow(10, std::clamp(db, -96.0, 48.0) / 40), r = 2 * std::sqrt(A) * al;
        double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
        switch (kind) {
        case LowPass: b1 = 1 - c; b0 = b2 = b1 / 2; a0 = 1 + al; a1 = -2 * c; a2 = 1 - al; break;
        case HighPass: b1 = -(1 + c); b0 = b2 = -b1 / 2; a0 = 1 + al; a1 = -2 * c; a2 = 1 - al; break;
        case BandPassPeak: b0 = s / 2; b2 = -b0; a0 = 1 + al; a1 = -2 * c; a2 = 1 - al; break;
        case BandPass: b0 = al; b2 = -al; a0 = 1 + al; a1 = -2 * c; a2 = 1 - al; break;
        case Notch: b0 = b2 = 1; b1 = a1 = -2 * c; a0 = 1 + al; a2 = 1 - al; break;
        case Peak: b0 = 1 + al * A; b1 = a1 = -2 * c; b2 = 1 - al * A; a0 = 1 + al / A; a2 = 1 - al / A; break;
        case HighShelf: b0 = A * (A + 1 + (A - 1) * c + r); b1 = -2 * A * (A - 1 + (A + 1) * c); b2 = A * (A + 1 + (A - 1) * c - r); a0 = A + 1 - (A - 1) * c + r; a1 = 2 * (A - 1 - (A + 1) * c); a2 = A + 1 - (A - 1) * c - r; break;
        case LowShelf: b0 = A * (A + 1 - (A - 1) * c + r); b1 = 2 * A * (A - 1 - (A + 1) * c); b2 = A * (A + 1 - (A - 1) * c - r); a0 = A + 1 + (A - 1) * c + r; a1 = -2 * (A - 1 + (A + 1) * c); a2 = A + 1 + (A - 1) * c - r; break;
        case LowPassOne: a1 = -std::exp(-w); b0 = 1 + a1; break;
        case HighPassOne: a1 = -std::exp(-w); b0 = (1 - a1) / 2; b1 = -b0; break;
        case AllPass: b0 = a2 = 1 - al; b1 = a1 = -2 * c; b2 = a0 = 1 + al; break;
        }
        return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
    }
    // Two channels, side by side. A change is spread over the whole of the piece, so that it doesn't click. (Anywhere between two steady filters is steady too.)
    void run(int kind, float hz, float q, float db, float* s, int n) {
        const auto want = shape(kind, double(hz), double(q), double(db)); const bool off = kind <= Off || kind >= KINDS; if (off && resting) return;
        std::array<double, 5> step; for (size_t i = 0; i < 5; i++) step[i] = (want[i] - now[i]) / n;
        for (int i = 0; i < n; i++) {
            for (size_t k = 0; k < 5; k++) now[k] += step[k];
            for (int c = 0; c < 2; c++) { const double in = double(s[i * 2 + c]); double out = now[0] * in + now[1] * x[c][0] + now[2] * x[c][1] - now[3] * y[c][0] - now[4] * y[c][1]; if (!(std::abs(out) < 1e6)) out = 0; if (std::abs(out) < 1e-20) out = 0; x[c][1] = x[c][0]; x[c][0] = in; y[c][1] = y[c][0]; y[c][0] = out; s[i * 2 + c] = float(out); }
        }
        now = want; resting = off;
    }
};
