// SPDX-License-Identifier: GPL-3.0-or-later
// Sound on its way from the Vita's output ports to the host. The machine's
// thread pushes; the host's audio thread pulls.
#pragma once
#include "common.h"
#include <array>
#include <memory>
#include <mutex>
#include <utility>

class Mixer {
public:
    static constexpr int PORTS = 24, RATE = 48000;
    // One port's samples: interleaved signed 16-bit, volumes 0..1 for left and right.
    void push(int port, const i16* pcm, u32 frames, u32 channels, u32 rate, float left, float right);
    void pull(float* stereo, u32 frames); // always fills it: silence where there's nothing
    void clear();
    std::pair<u32, u32> trouble();        // since last asked: how many times it ran dry, and how many milliseconds were skipped or dropped
private:
    static constexpr u32 SIZE = 1 << 18;  // frames; five seconds, as one buffer can be over one
    struct Port { std::vector<float> data = std::vector<float>(SIZE * 2); u32 block = 0; u64 in = 0, out = 0; double phase = 0; float last[2] = {0, 0}; bool playing = false; };
    std::array<std::unique_ptr<Port>, PORTS> ports_;
    u32 dry_ = 0; u64 lost_ = 0; std::mutex lock_;
};
