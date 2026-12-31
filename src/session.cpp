// SPDX-License-Identifier: GPL-3.0-or-later
#include "session.h"
#include <mutex>
#include <algorithm>
#include <chrono>
#include <utility>

static std::string sound_trouble(Mixer& m) { auto [dry, lost] = m.trouble(); return dry || lost ? fmt("; sound ran dry %u times, %u ms lost", dry, lost) : ""; }

static u64 us() { using namespace std::chrono; return u64(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count()); }

Session::Session(const std::string& path, const std::string& data_dir, std::function<void(u64)> work) : on_work(std::move(work)), machine_(std::make_unique<Machine>(data_dir)), path_(path), data_(data_dir) {
    machine_->kernel.real_time = true;
    machine_->env.echo = false;
    machine_->load(path); title_ = machine_->title;
    machine_->kernel.each_round = [this] { return round(); };
    thread_ = std::thread([this] { run(); });
}
Session::~Session() {
    { std::lock_guard g(lock_); quit_ = true; }
    changed_.notify_all(); drawn_.notify_all();
    thread_.join();
}
// One program can ask for another to be run in its place. It gets a machine to itself, as it would on the Vita.
void Session::hand_over() {
    const std::string next = machine_->env.next; const auto args = machine_->env.next_args;
    std::scoped_lock g(lock_, sound_lock_); std::string printed = machine_->env.output; machine_.reset(); // (the old one goes first: there's only room for one)
    machine_ = std::make_unique<Machine>(data_); machine_->kernel.real_time = true; machine_->env.echo = false; machine_->env.output = printed;
    answers_.clear(); dialog_ = {}; last_vblank_ = second_ = flips_ = 0; paced_at_ = idle_then_ = 0; stuck_flips_ = 0; stuck_ = 0; missing_.clear();
    machine_->load(path_, next, args); machine_->kernel.each_round = [this] { return round(); };
}
void Session::run() {
    std::string end; State s = State::Failed;
    try {
        if (on_work) on_work(0);
        for (machine_->run(); machine_->kernel.stop == Kernel::Stop::Exit && !machine_->env.next.empty(); machine_->run()) hand_over();
        auto& k = machine_->kernel;
        switch (k.stop) {
        case Kernel::Stop::Exit: s = State::Ended; end = k.exit_code ? fmt("It finished, with code %d.", int(k.exit_code)) : "It finished."; break;
        case Kernel::Stop::Deadlock: end = "Every part of it is waiting for something that will never come."; break;
        case Kernel::Stop::Limit: s = State::Ended; break;
        default: end = k.trouble; if (end.empty() || end.back() != '.') end += "."; for (auto& [p, c] : machine_->env.problems) if (p.compare(0, 8, "The game") == 0 || p.find("all there") != p.npos || p.find("kind of file") != p.npos) end = p + "\n\n" + end; break;
        }
    } catch (const std::exception& e) { end = e.what(); }
    logf(Log::Info, "stopped: %s", end.c_str());
    std::lock_guard g(lock_);
    ending_ = end; state_ = s; drawn_.notify_all();
}
// How much of each frame's time is work? If it gets near all of it while there's still idle time, the
// processor is being run too slowly, so stay awake more. Ease off again when there's plenty to spare.
void Session::pace(u64 vblank) {
    Kernel& k = machine_->kernel; u64 t = us(), span = t - paced_at_, idle = k.idle_us - idle_then_, n = vblank - last_vblank_;
    paced_at_ = t; idle_then_ = k.idle_us;
    if (!n || n > 6 || span > 200000) return; // just started, or been paused
    u64 work = (span > idle ? span - idle : 0) / n; work_all_ += work * n;
    if (on_work) on_work(work);
    worst_ = std::max(worst_, work);
    if (work > 9000) k.awake_us = std::min<u64>(k.awake_us + 500, 12000);
    if (++frames_ < 60) return;
    load_ = float(worst_) / 16683.f;
    if (worst_ < 6500) k.awake_us -= std::min<u64>(k.awake_us, 250);
    frames_ = 0; worst_ = 0;
}
// Between slices, on the machine's thread.
bool Session::round() {
    Machine& m = *machine_;
    u64 vblank = u64(double(m.kernel.now()) * 59.940056 / 1e6);
    std::unique_lock g(lock_);
    if (quit_) return false;
    if (paused_) {
        u64 from = us();
        changed_.wait(g, [&] { return !paused_ || quit_; });
        m.kernel.skip(us() - from); paced_at_ = 0;
        return !quit_;
    }
    for (auto& a : answers_) answer_dialog(m.env, a.id, a.button, a.text);
    answers_.clear();
    if (vblank == last_vblank_) return true;
    pace(vblank); last_vblank_ = vblank;
    m.env.input = input_;
    dialog_ = m.env.dialog; if (!m.env.open_page.empty()) std::swap(page_, m.env.open_page), m.env.open_page.clear();
    if (m.env.fb.base && m.env.showing && m.env.showing()) { u32 w, h; if (m.env.shown(frame_.pixels, w, h)) { frame_.width = w; frame_.height = h; fresh_ = true; drawn_.notify_one(); } }
    else if (const FrameBuffer& f = m.env.fb; f.base) {
        frame_.width = f.width; frame_.height = f.height; frame_.pixels.resize(size_t(f.width) * f.height);
        for (u32 y = 0; y < f.height && m.mem.valid(f.base + y * f.pitch * 4, f.width * 4); y++) {
            const u8* s = m.mem.base() + f.base + y * f.pitch * 4; u32* d = &frame_.pixels[size_t(y) * f.width];
            std::memcpy(d, s, f.width * 4);
            if (f.format) for (u32 x = 0; x < f.width; x++) { u32 p = d[x]; d[x] = (p >> 2 & 0xFF) | (p >> 12 & 0xFF) << 8 | (p >> 22 & 0xFF) << 16; }
        }
        fresh_ = true; drawn_.notify_one();
    }
    if (u64 t = m.kernel.now(); t - second_ >= 1000000) {
        fps_ = float(double(m.env.flips - flips_) * 1e6 / double(t - second_)); flips_ = m.env.flips; second_ = t;
        if (++seconds_ % 5 == 0 && m.env.report && m.env.flips != stuck_flips_ && reports_++ < 400) { logf(Log::Info, "%.0f frames a second, %.0f%% busy; in 5 seconds: the program took %.0f ms, %s%s", double(fps_), double(load_) * 100, double(work_all_ - work_then_) / 1000, m.env.report().c_str(), sound_trouble(m.env.mixer).c_str()); work_then_ = work_all_; }
        // Nothing new to see for a while? Say what everything's waiting for, a few times over.
        stuck_ = m.env.flips == stuck_flips_ ? stuck_ + 1 : 0; stuck_flips_ = m.env.flips;
        if ((stuck_ == 5 || stuck_ == 15 || stuck_ == 40) && told_stuck_++ < 12) { logf(Log::Info, "no new picture for %u seconds (%llu so far); its threads:", stuck_, (unsigned long long)m.env.flips); std::string all = m.kernel.describe_threads(); for (size_t i = 0; i < all.size();) { size_t j = std::min(all.find('\n', i), all.size()); logf(Log::Info, "%s", all.substr(i, j - i).c_str()); i = j + 1; } }
        missing_.clear(); for (auto& [n, c] : m.hle.missing) missing_.push_back(n);
        std::lock_guard pg(m.env.problem_lock); problems_.clear(); for (auto& [n, c] : m.env.problems) problems_.push_back(n);
        auto& o = m.env.output; if (o.size() > 16384) o.erase(0, o.size() - 8192);
        printed_ = o.size() > 4096 ? o.substr(o.size() - 4096) : o;
    }
    return true;
}
Dialog Session::dialog() { std::lock_guard g(lock_); return state_ != State::Running || dialog_.done ? Dialog{} : dialog_; }
void Session::answer(u64 id, int button, const std::string& text) { std::lock_guard g(lock_); if (dialog_.id == id) { dialog_.done = true; answers_.push_back({id, button, text}); } }
std::string Session::page() { std::lock_guard g(lock_); return std::exchange(page_, {}); }
std::vector<std::string> Session::problems() {
    std::lock_guard g(lock_);
    if (state_ != State::Running) { problems_.clear(); for (auto& [n, c] : machine_->env.problems) problems_.push_back(n); }
    return problems_;
}
void Session::pause(bool on) { { std::lock_guard g(lock_); paused_ = on; } changed_.notify_all(); }
void Session::buttons(u32 b, u8 lx, u8 ly, u8 rx, u8 ry) { std::lock_guard g(lock_); input_.buttons = b; input_.lx = lx; input_.ly = ly; input_.rx = rx; input_.ry = ry; }
void Session::touch(int panel, std::vector<Input::Touch> f) { std::lock_guard g(lock_); input_.touch[panel & 1] = std::move(f); }
void Session::tilt(const float* a, const float* g) { std::lock_guard l(lock_); std::copy_n(a, 3, input_.accel); std::copy_n(g, 3, input_.gyro); }
void Session::sound(float* out, u32 n) { std::lock_guard g(sound_lock_); if (machine_) machine_->env.mixer.pull(out, n); else std::fill(out, out + n * 2, 0.f); }
bool Session::next_frame(Frame& out, int wait) {
    std::unique_lock g(lock_);
    drawn_.wait_for(g, std::chrono::milliseconds(wait), [&] { return fresh_ || quit_; });
    if (!fresh_ || quit_) return false;
    // Swapped rather than copied: the machine waits for this lock.
    fresh_ = false; std::swap(out, frame_);
    return true;
}
std::string Session::ending() { std::lock_guard g(lock_); return ending_; }
std::string Session::printed() { std::lock_guard g(lock_); return state_ == State::Running ? printed_ : machine_->env.output; }
std::vector<std::string> Session::missing() {
    std::lock_guard g(lock_);
    if (state_ != State::Running) { missing_.clear(); for (auto& [n, c] : machine_->hle.missing) missing_.push_back(n); }
    return missing_;
}
