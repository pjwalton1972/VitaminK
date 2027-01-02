// SPDX-License-Identifier: GPL-3.0-or-later
// A front end with no window, for development and automatic tests.
#include "import.h"
#include "adding.h"
#include "fetch.h"
#include "session.h"
#include <iostream>
#include <sstream>
#include <cstdlib>
#include <zlib.h>

static void write_png(Env& e, const std::string& path) {
    const FrameBuffer& f = e.fb;
    if (!f.base) throw Error("the program hasn't put anything on the screen");
    Bytes raw;
    for (u32 y = 0; y < f.height; y++) {
        raw.push_back(0);
        const u8* s = e.mem.host(f.base + y * f.pitch * 4, f.width * 4);
        for (u32 x = 0; x < f.width; x++) {
            u32 p; std::memcpy(&p, s + x * 4, 4);
            if (f.format) for (int i = 0; i < 3; i++) raw.push_back(u8(p >> (i * 10 + 2)));
            else for (int i = 0; i < 3; i++) raw.push_back(u8(p >> (i * 8)));
        }
    }
    uLongf n = compressBound(uLong(raw.size())); Bytes z(n);
    compress(z.data(), &n, raw.data(), uLong(raw.size())); z.resize(n);
    FILE* o = fopen(path.c_str(), "wb"); if (!o) throw Error("can't write " + path);
    auto be = [](u32 v) { return Bytes{u8(v >> 24), u8(v >> 16), u8(v >> 8), u8(v)}; };
    auto chunk = [&](const char* tag, const Bytes& d) {
        Bytes b(tag, tag + 4); b.insert(b.end(), d.begin(), d.end());
        Bytes len = be(u32(d.size())), crc = be(u32(crc32(0, b.data(), uInt(b.size()))));
        fwrite(len.data(), 1, 4, o); fwrite(b.data(), 1, b.size(), o); fwrite(crc.data(), 1, 4, o);
    };
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, o);
    Bytes h = be(f.width), hh = be(f.height); h.insert(h.end(), hh.begin(), hh.end());
    for (u8 c : {8, 2, 0, 0, 0}) h.push_back(c);
    chunk("IHDR", h); chunk("IDAT", z); chunk("IEND", {}); fclose(o);
}
static void write_wav(const std::string& path, const std::vector<i16>& s) {
    FILE* o = fopen(path.c_str(), "wb"); if (!o) throw Error("can't write " + path);
    u32 n = u32(s.size() * 2), h[11] = {0x46464952, n + 36, 0x45564157, 0x20746D66, 16, 0x00020001, 48000, 192000, 0x00100004, 0x61746164, n};
    fwrite(h, 4, 11, o); fwrite(s.data(), 2, s.size(), o); fclose(o);
}
static int usage() {
    fprintf(stderr, "usage: vitamink [options] program.vpk|.self|.velf\n"
        "  --seconds N      stop after N seconds of Vita time (default 60)\n"
        "  --steer T        from T seconds on, save the screenshot, then wait for a line of buttons to press (such as \"10 10 4000:1.5\" (with ! after it for no pause), or \"@128,0:2\" for the left stick, or \"#960,544\" to tap the screen, or \"?SCENES:STEP:FOLDER\", as VITAMINK_FRAME), and so on\n"
        "  --screenshot F   save the screen as a PNG when it stops\n"
        "  --every N        with --screenshot, save numbered ones every N seconds as well\n"
        "  --import DIR     bring in system files from your own Vita, into the --data folder\n"
        "  --add FROM       add a game from a folder, a .zip or a .7z, into the --data folder\n"
        "  --game ID        which one it is, if that can't be told\n"
        "  --vita ADDRESS   with --add: fetch it from the Vita there first, by FTP\n"
        "  --data DIR       folder that holds ux0/ and so on\n"
        "  --press T:BITS   hold these buttons (hex) from T seconds; repeatable\n"
        "  --touch T:X,Y    hold a finger on the front panel from T seconds, or with -1,-1 lift it; repeatable\n"
        "  --stick T:X,Y    push the left stick from T seconds: 0 to 255 each way, 128 in the middle; repeatable\n"
        "  --look T:X,Y     the same for the right stick; --back T:X,Y, a finger on the back panel; --tilt T:X,Y,Z, which way is down (0,0,-1 lying flat)\n"
        "  --type TEXT      answer the keyboard with this; repeatable, used in turn (otherwise it's cancelled)\n"
        "  --answer N       answer message boxes with button N, counting from 1; repeatable (otherwise the first)\n"
        "  --wav F          save the sound\n"
        "  --real-time      use the real clock instead of simulated time\n"
        "  --play           run as the app does, in real time, and report the speed each second\n"
        "  --ours           use our own libraries even where Sony's have been brought in\n"
        "  --program F      start this program of the game's, rather than eboot.bin\n"
        "  --language N     what the Vita's set to, as SceSystemParam counts them, rather than by where the game's from\n"
        "  --info           list the program's imports and stop\n"
        "  -v, -vv          say more\n");
    return 2;
}
int main(int argc, char** argv) try {
    std::string first = "eboot.bin", path, shot, data, wav, import, adding, game, vita; double every = 0, seconds = 60; std::vector<std::string> typed; std::vector<int> answers; double steer = -1; bool info = false, ours = false, real = false, play = false;
    std::multimap<double, std::function<void(Input&)>> script;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i]; auto val = [&]() -> std::string { if (i + 1 >= argc) throw Error(a + " needs a value"); return argv[++i]; };
        if (a == "--seconds") seconds = std::stod(val());
        else if (a == "--steer") steer = std::stod(val());
        else if (a == "--screenshot") shot = val();
        else if (a == "--every") every = std::stod(val());
        else if (a == "--wav") wav = val();
        else if (a == "--data") data = val();
        else if (a == "--import") import = val();
        else if (a == "--add") adding = val();
        else if (a == "--vita") vita = val();
        else if (a == "--game") game = val();
        else if (a == "--press") { std::string v = val(); u32 b = u32(std::stoul(v.substr(v.find(':') + 1), nullptr, 16)); script.emplace(std::stod(v), [b](Input& i) { i.buttons = b; }); }
        else if (a == "--touch") { double t; int x, y; if (sscanf(val().c_str(), "%lf:%d,%d", &t, &x, &y) != 3) return usage(); script.emplace(t, [x, y](Input& i) { i.touch[0].clear(); if (x >= 0) i.touch[0] = {{0, i16(x), i16(y)}}; }); }
        else if (a == "--back") { double t; int x, y; if (sscanf(val().c_str(), "%lf:%d,%d", &t, &x, &y) != 3) return usage(); script.emplace(t, [x, y](Input& i) { i.touch[1].clear(); if (x >= 0) i.touch[1] = {{0, i16(x), i16(y)}}; }); }
        else if (a == "--look") { double t; int x, y; if (sscanf(val().c_str(), "%lf:%d,%d", &t, &x, &y) != 3) return usage(); script.emplace(t, [x, y](Input& i) { i.rx = u8(x); i.ry = u8(y); }); }
        else if (a == "--tilt") { double t; float x, y, z; if (sscanf(val().c_str(), "%lf:%f,%f,%f", &t, &x, &y, &z) != 4) return usage(); script.emplace(t, [x, y, z](Input& i) { i.accel[0] = x; i.accel[1] = y; i.accel[2] = z; }); }
        else if (a == "--stick") { double t; int x, y; if (sscanf(val().c_str(), "%lf:%d,%d", &t, &x, &y) != 3) return usage(); script.emplace(t, [x, y](Input& i) { i.lx = u8(x); i.ly = u8(y); }); }
        else if (a == "--type") typed.push_back(val());
        else if (a == "--answer") answers.push_back(std::stoi(val()));
        else if (a == "--real-time") real = true;
        else if (a == "--play") play = true;
        else if (a == "--ours") ours = true;
        else if (a == "--language") g_language = std::stoi(val()); else if (a == "--info") info = true; else if (a == "--program") first = val();
        else if (a == "-v") g_log_level = Log::Info;
        else if (a == "-vv") g_log_level = Log::Trace;
        else if (a[0] == '-') return usage();
        else path = a;
    }
    if (!vita.empty()) { // --vita ADDRESS --add ux0:/app/ID fetches it first; without --add, it lists a folder
        if (adding.empty()) { for (auto& f : vita_list(vita, path)) printf("%s%s %llu\n", f.name.c_str(), f.folder ? "/" : "", static_cast<unsigned long long>(f.size)); return 0; }
        if (data.empty()) throw Error("--add needs --data too"); Adding p; printf("fetched %zu\n", vita_fetch(vita, adding, data, p)); adding = data + "/fetched";
    }
    if (!adding.empty()) { if (data.empty()) throw Error("--add needs --data too"); Adding p; Added r = add_game(adding, data, game, p); printf("%s: %s\n%s\n", r.id.empty() ? "?" : r.id.c_str(), r.ready ? "ready" : "not ready", r.text.c_str()); return r.ready ? 0 : 1; }
    if (!import.empty()) { if (data.empty()) throw Error("--import needs --data too"); printf("%s\n", import_folder(import, data).c_str()); if (path.empty()) return 0; }
    if (path.empty()) return usage();
    if (play) {
        Session s(path, data); Session::Frame f, last; u32 seen = 0; Input held;
        for (auto from = std::chrono::steady_clock::now(), next = from + std::chrono::seconds(1); s.state() == Session::State::Running;) {
            if (s.next_frame(f, 20)) { seen++; std::swap(f, last); }
            auto t = std::chrono::steady_clock::now(); while (!script.empty() && script.begin()->first <= std::chrono::duration<double>(t - from).count()) { script.begin()->second(held); script.erase(script.begin()); s.buttons(held.buttons, held.lx, held.ly, held.rx, held.ry); }
            if (t < next) continue;
            next += std::chrono::seconds(1); printf("%.0f made, %u shown, work at most %.0f%% of a frame\n", s.fps(), seen, s.load() * 100); fflush(stdout); seen = 0;
            if (t - from > std::chrono::duration<double>(seconds)) break;
        }
        if (!shot.empty()) if (FILE* o = fopen(shot.c_str(), "wb")) { fprintf(o, "P6 %u %u 255\n", last.width, last.height); for (u32 p : last.pixels) { const u8 c[3] = {u8(p), u8(p >> 8), u8(p >> 16)}; fwrite(c, 1, 3, o); } fclose(o); } // (a .ppm)
        return 0;
    }
    std::string program = first; std::vector<std::string> args; std::vector<i16> sound; double before = 0, next_shot = every; // (one program can hand over to another)
again:
    auto mp = std::make_unique<Machine>(data); Machine& m = *mp;
    m.kernel.real_time = real;
    m.real_modules = !ours; m.load(path, program, args);
    if (info) {
        printf("%s\n", m.title.c_str()); int missing = 0;
        for (auto& i : m.linker.imports) { bool ok = m.hle.implemented(i.library, i.nid); missing += !ok; printf("  %s %s\n", ok ? "  " : "no", m.hle.name(i.library, i.nid).c_str()); }
        printf("%zu functions, %d not implemented\n", m.linker.imports.size(), missing);
        return 0;
    }
    m.env.on_dialog = [&](const Dialog& d) {
        logf(Log::Info, "%s: %s%s", d.kind == Dialog::Keyboard ? "keyboard" : "message", d.title.c_str(), d.text.c_str());
        if (d.kind == Dialog::Message) { if (d.buttons.empty()) return; int b = 1; if (!answers.empty()) { b = answers.front(); answers.erase(answers.begin()); } answer_dialog(m.env, d.id, b, ""); }
        else if (typed.empty()) answer_dialog(m.env, d.id, 0, "");
        else { std::string t = typed.front(); typed.erase(typed.begin()); answer_dialog(m.env, d.id, 1, t); }
    };
    u64 heard = 0;
    m.kernel.each_round = [&] {
        if (!wav.empty()) for (u64 due = m.kernel.now() * 48 / 1000; heard + 480 <= due; heard += 480) {
            float b[960]; m.env.mixer.pull(b, 480); for (float x : b) sound.push_back(i16(x * 32767));
        }
        double t = before + double(m.kernel.now()) / 1e6;
        if (steer >= 0 && t >= steer) { // stops, shows the screen and waits to be told what's next
            if (!shot.empty()) try { write_png(m.env, shot); } catch (const Error&) {}
            std::string line; printf("%.1f, next? (%llu frames)\n", t, (unsigned long long)m.env.flips); fflush(stdout); steer = -1; if (std::getline(std::cin, line)) { steer = t + .1; std::istringstream words(line); for (std::string w; words >> w;) { if (w[0] == '?') { m.env.probe_next = w.substr(1); continue; } if (int x, y; w[0] == '#') { if (sscanf(w.c_str(), "#%d,%d", &x, &y) < 2) continue; script.emplace(steer, [x, y](Input& i) { i.touch[0] = {{0, i16(x), i16(y)}}; }); script.emplace(steer + .1, [](Input& i) { i.touch[0].clear(); }); steer += 1; continue; } if (int x, y; w[0] == '@') { float held = .2f; if (sscanf(w.c_str(), "@%d,%d:%f", &x, &y, &held) < 2) continue; script.emplace(steer, [x, y](Input& i) { i.lx = u8(x); i.ly = u8(y); }); script.emplace(steer + held, [](Input& i) { i.lx = i.ly = 128; }); steer += held + .2; continue; } char* rest; const u32 b = u32(strtoul(w.c_str(), &rest, 16)); const double held = *rest == ':' ? atof(rest + 1) : .2, rest_after = w.back() == '!' ? .05 : .8; script.emplace(steer, [b](Input& i) { i.buttons = b; }); script.emplace(steer + held, [](Input& i) { i.buttons = 0; }); steer += held + rest_after; } m.env.blind_until = u64(std::max(0., steer - 1) * 1e6); } // (nobody sees what's between)
        }
        while (!script.empty() && script.begin()->first <= t) { script.begin()->second(m.env.input); script.erase(script.begin()); }
        if (every > 0 && !shot.empty() && t >= next_shot) { std::string stem = shot.substr(0, shot.rfind('.')); try { write_png(m.env, stem + fmt("-%03d.png", int(next_shot))); } catch (const Error&) {} next_shot += every; } // (nothing to see yet is fine)
        return t < seconds;
    };
    m.run();
    if (m.kernel.stop == Kernel::Stop::Exit && !m.env.next.empty()) { before += double(m.kernel.now()) / 1e6; program = m.env.next; args = m.env.next_args; for (auto& [n, c] : m.hle.missing) logf(Log::Warn, "not implemented: %s, called %llu times", n.c_str(), (unsigned long long)c); mp.reset(); goto again; }
    if (!wav.empty()) write_wav(wav, sound);
    if (!shot.empty()) write_png(m.env, shot);
    for (auto& [n, c] : m.hle.missing) logf(Log::Warn, "not implemented: %s, called %llu times", n.c_str(), (unsigned long long)c);
    switch (m.kernel.stop) {
    case Kernel::Stop::Exit: logf(Log::Info, "exited with %u after %.3f s", m.kernel.exit_code, double(m.kernel.now()) / 1e6); return int(m.kernel.exit_code & 0xFF);
    case Kernel::Stop::Limit: logf(Log::Info, "time's up"); { logf(Log::Info, "what each thread was doing:"); std::string t = m.kernel.describe_threads(); for (size_t i = 0, n; (n = t.find('\n', i)) != std::string::npos; i = n + 1) logf(Log::Info, "%s", t.substr(i, n - i).c_str()); } return 0;
    case Kernel::Stop::Deadlock: logf(Log::Error, "every thread is waiting:\n%s", m.kernel.describe_threads().c_str()); return 101;
    default: return 102;
    }
} catch (const std::exception& e) { logf(Log::Error, "%s", e.what()); return 100; }
