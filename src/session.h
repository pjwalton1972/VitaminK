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

    Session(const std::string& path, const std::string& data_dir, std::function<void(u64)> on_work = {}); // throws if it can't be loaded
    ~Session();
    void pause(bool on);
    void buttons(u32 bits, u8 lx, u8 ly, u8 rx, u8 ry);
    void touch(int panel, std::vector<Input::Touch> fingers);
    void tilt(const float* accel, const float* gyro); // three of each, as SceMotion has them: right, up and out of the screen; in g, with -1 for what's down, and radians a second
    void sound(float* stereo, u32 frames);
    bool next_frame(Frame& out, int wait_ms);   // false if there's nothing new

    State state() const { return state_; }
    std::string title() const { return title_; }
    std::string ending();                       // how it ended, for people
    std::string printed();                      // the end of what it's printed
    std::vector<std::string> missing();         // functions it wanted that we don't have
    std::vector<std::string> problems();        // things that couldn't be drawn or done
    Dialog dialog();                            // what the program is asking; kind is None if it isn't
    void answer(u64 id, int button, const std::string& text);
    std::string page();                         // a web page it wants opened, once
    float fps() const { return fps_; }          // frames the program made in the last second
    float load() const { return load_; }        // the most of a frame's time that the work took lately: 1 is all of it
    // Called on the machine's thread: once at the start with 0, then with each frame's work, in microseconds.
    std::function<void(u64)> on_work;
private:
    void run(); bool round(); void hand_over();
    std::unique_ptr<Machine> machine_; std::string path_, data_, title_; std::mutex sound_lock_;
    std::mutex lock_; std::condition_variable changed_, drawn_;
    Input input_; bool paused_ = false, quit_ = false, fresh_ = false;
    Frame frame_; std::string ending_, printed_; std::vector<std::string> missing_, problems_; Dialog dialog_; struct Answer { u64 id; int button; std::string text; }; std::vector<Answer> answers_; std::string page_;
    u64 work_all_ = 0, work_then_ = 0; u32 seconds_ = 0, reports_ = 0, stuck_ = 0, told_stuck_ = 0; u64 stuck_flips_ = 0;
    std::atomic<State> state_{State::Running}; std::atomic<float> fps_{0}, load_{0};
    void pace(u64 vblank);
    u64 paced_at_ = 0, idle_then_ = 0, worst_ = 0; u32 frames_ = 0;
    u64 last_vblank_ = 0, second_ = 0, flips_ = 0;
    std::thread thread_;
};
