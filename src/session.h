// SPDX-License-Identifier: GPL-3.0-or-later
// One program being played, on a thread of its own: what an app talks to.
// Everything here can be called from any thread.
#pragma once
#include "machine.h"
#include <atomic>
#include <condition_variable>
#include <thread>

class Session {
public:
    struct Frame { u32 width = 0, height = 0; std::vector<u32> pixels; }; // bytes R, G, B, X
    enum class State { Running, Ended, Failed };

    Session(const std::string& path, const std::string& data_dir); // throws if it can't be loaded
    ~Session();
    void pause(bool on);
    void buttons(u32 bits, u8 lx, u8 ly, u8 rx, u8 ry);
    void touch(int panel, std::vector<Input::Touch> fingers);
    void sound(float* stereo, u32 frames);
    bool next_frame(Frame& out, int wait_ms);   // false if there's nothing new
    void show_again();                          // give the last frame out once more (a new window, say)

    State state() const { return state_; }
    std::string title() const { return machine_->title; }
    std::string ending();                       // how it ended, for people
    std::string printed();                      // the end of what it's printed
    std::vector<std::string> missing();         // functions it wanted that we don't have
    float fps() const { return fps_; }          // frames the program made in the last second
private:
    void run(); bool round();
    std::unique_ptr<Machine> machine_;
    std::mutex lock_; std::condition_variable changed_, drawn_;
    Input input_; bool paused_ = false, quit_ = false, fresh_ = false;
    Frame frame_; std::string ending_, printed_; std::vector<std::string> missing_;
    std::atomic<State> state_{State::Running}; std::atomic<float> fps_{0};
    u64 last_vblank_ = 0, second_ = 0, flips_ = 0;
    std::thread thread_;
};
