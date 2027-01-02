// SPDX-License-Identifier: GPL-3.0-or-later
// Our own versions of the Vita's system functions, written as ordinary C++
// functions. Arguments and results are moved to and from ARM registers here.
#pragma once
#include <mutex>
#pragma GCC diagnostic ignored "-Wformat-security"
#include "../audio.h"
#include "../kernel.h"
#include "../vfs.h"
#include <set>
#include <tuple>
#include <type_traits>
#include <unordered_map>

struct FrameBuffer { u32 base = 0, pitch = 0, format = 0, width = 0, height = 0; };
struct Input {
    u32 buttons = 0; u8 lx = 128, ly = 128, rx = 128, ry = 128;
    struct Touch { u8 id; i16 x, y; };
    std::vector<Touch> touch[2];    // front, back; in panel units, 1920 x 1088
    float accel[3] = {0, 0, -1}, gyro[3]{};
};

// Something for a person to answer. Whoever runs the machine shows it and calls answer_dialog.
struct Dialog {
    enum Kind { None, Message, Keyboard } kind = None;
    u64 id = 0; std::string title, text;
    std::vector<std::string> buttons; std::vector<u32> ids; int progress = -1; u32 mode = 0;   // a message; with no buttons, the program closes it
    bool password = false, multiline = false, cancel = false; u32 input = 0, max = 0, buffer = 0; // the keyboard; input 2 and 3 are numbers, 4 a web address, 5 an email address
    bool done = false, aborted = false; int button = 0;                                        // 0 for none or cancel, otherwise counting from 1
};
inline int g_language = -1; // for every program: as SceSystemParam counts them, or -1 to go by where the game's from
struct Env;
void answer_dialog(Env& e, u64 id, int button, const std::string& text); // on the machine's thread

struct Gxm;                                // the graphics library, in gxm.cpp

struct Env {
    Memory& mem; Cpu& cpu; Kernel& kernel; Vfs& vfs;
    FrameBuffer fb; u64 flips = 0, shown_at = 0, blind_until = 0, pad_read = 0; std::string probe_next; std::function<void(u32 base, u32 w, u32 h, u32 pitch)> on_show; std::function<bool()> showing; std::function<bool(std::vector<u32>&, u32& w, u32& h)> shown; std::function<std::string()> report; // (if `showing`, what's on the screen isn't in memory, but given by `shown` when there's a new one)
    Input input; Mixer mixer;
    std::string next; std::vector<std::string> next_args; // the program that this one wants run in its place
    std::string output;                // what the program has printed
    bool echo = true;
    std::shared_ptr<Gxm> gxm; std::shared_ptr<void> motion, gestures, net, fonts, overlays, ngs, sas, atrac, saves, trophies, films, reels, fibers;
    Dialog dialog; std::function<void(const Dialog&)> on_dialog;
    char region() const { const char c = vfs.title_id.size() == 9 && !vfs.title_id.compare(0, 3, "PCS") ? vfs.title_id[3] : 'B'; return c == 'C' || c == 'G' ? 'J' : c == 'A' || c == 'E' ? 'U' : c == 'D' || c == 'H' ? 'A' : 'E'; } // Japan, America, the rest of Asia, or Europe
    u32 speaks() const { const char r = region(); return g_language >= 0 ? u32(g_language) : r == 'J' ? 0 : r == 'U' ? 1 : r == 'A' ? 10 : 18; }
    std::function<Module*(const std::string& path, std::vector<Module*>& before, u32& error)> load_module; // a library, while the program's running, and any that it needs first
    std::function<void(Module&)> unload_module;
    std::string open_page;             // a web address the program wants shown
    std::map<std::string, u64> problems; // things that couldn't be done properly, for people to read
    std::mutex problem_lock;             // (drawing has a thread of its own)
    void problem(const std::string& s) { std::lock_guard g(problem_lock); if (!problems[s]++) logf(Log::Warn, "%s", s.c_str()); }
    u64 unix_start = 1767225600000000; // 1 Jan 2026, unless running in real time
    void print(const std::string& s) { output += s; if (echo) { fwrite(s.data(), 1, s.size(), stdout); fflush(stdout); } }
    u64 unix_us() const { return unix_start + kernel.now(); }
};

template <class T> struct Ptr {
    u32 addr = 0;
    explicit operator bool() const { return addr != 0; }
    T read(Env& e, u32 i = 0) const { return e.mem.read<T>(addr + i * u32(sizeof(T))); }
    void write(Env& e, T v, u32 i = 0) const { e.mem.write<T>(addr + i * u32(sizeof(T)), v); }
};
struct Str { u32 addr = 0; std::string get(Env& e) const { return addr ? e.mem.cstr(addr) : ""; } };

// Walks the arguments of a call (hard-float AAPCS), including variadic ones.
class Args {
public:
    explicit Args(Env& e) : e_(e) {}
    Args(Env& e, u32 list) : e_(e), list_(list) {}   // a va_list: everything's in memory, one after another
    u32 word() { u32 i = n_++; if (list_) return e_.mem.read<u32>(list_ + i * 4); return i < 4 ? e_.cpu.regs()[i] : e_.mem.read<u32>(e_.cpu.regs()[13] + (i - 4) * 4); }
    u64 dword() { n_ += n_ & 1; u64 lo = word(); return lo | u64(word()) << 32; }
    template <class T> T next() {
        if constexpr (std::is_same_v<T, float>) { float f; std::memcpy(&f, &e_.cpu.vfp()[f_++], 4); return f; }
        else if constexpr (std::is_same_v<T, Args>) return *this;
        else if constexpr (std::is_class_v<T>) return T{word()};
        else if constexpr (sizeof(T) == 8) return T(dword());
        else return T(word());
    }
private:
    Env& e_; u32 n_ = 0, f_ = 0, list_ = 0;
};

class Hle {
public:
    Hle(Env& e, Linker& l);
    void call(u32 import_index);
    bool implemented(u32 lib, u32 nid) const { return table_.count(Linker::key(lib, nid)) != 0; }
    std::string name(u32 lib, u32 nid) const;
    std::map<std::string, u64> missing;   // what was called that we don't have, and how often

    // `names` may list several names for the same thing, in the same library, separated by spaces.
    template <class R, class... A> void add(const char* lib, const char* names, R (*fn)(Env&, A...)) {
        bind(lib, names, [fn](Env& e) {
            Args a(e);
            std::tuple<A...> t{a.next<A>()...}; // (braces: left to right)
            auto go = [&] { return std::apply([&](A... x) { return fn(e, x...); }, t); };
            Thread* self = e.kernel.current;
            if constexpr (std::is_void_v<R>) go();
            else {
                R r = go();
                // A parked thread gets its result when it's woken.
                if (self->state != TState::Ready) return;
                if constexpr (std::is_same_v<R, float>) std::memcpy(&e.cpu.vfp()[0], &r, 4);
                else if constexpr (sizeof(R) == 8) { e.cpu.regs()[0] = u32(r); e.cpu.regs()[1] = u32(u64(r) >> 32); }
                else e.cpu.regs()[0] = u32(r);
            }
        });
    }
    // System calls of our own, for small pieces of guest code that we write ourselves.
    static constexpr u32 INTERNAL = 0xFFFF00;
    void add_internal(u32 number, std::function<void(Env&)> fn) { internal_[number] = std::move(fn); }
private:
    using Fn = std::function<void(Env&)>;
    std::map<u32, Fn> internal_;
    void bind(const char* lib, const char* names, Fn fn);
    Env& env_; Linker& linker_;
    std::unordered_map<u64, Fn> table_;
    std::vector<char> willing_;       // which are the calls that a thread's callbacks may interrupt
    u32 called_back_ = 0;
    bool call_back(u32 stub);         // true if there's one to call first
    std::vector<const Fn*> fast_;
};

std::string guest_format(Env& e, const std::string& f, Args a); // printf, reading guest arguments

void register_reels(Hle&); void register_pictures(Hle&); void register_threads(Hle&); void register_system(Hle&); void register_io(Hle&); void register_devices(Hle&); void register_rtc(Hle&); void register_http(Hle&); void register_fios(Hle&); void register_ngs(Hle&); void register_saves(Hle&); void register_np(Hle&); void register_films(Hle&); void register_sas(Hle&); void register_atrac(Hle&); void register_gestures(Hle&); void register_fibers(Hle&); void register_mono(Hle&);
void register_online(Hle&); void register_audio(Hle&); void register_services(Hle&); void register_gxm(Hle&); void register_dialogs(Hle&); void register_net(Hle&); void register_fonts(Hle&);
