// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pete Walton
// The Android app's side of the emulator: a window, sound, and calls from Kotlin.
#include "import.h"
#include "adding.h"
#include "fetch.h"
#include "session.h"
#include <aaudio/AAudio.h>
#include <android/log.h>
#include <android/native_window_jni.h>
#include <dlfcn.h>
#include <jni.h>
#include <sys/resource.h>
#include <unistd.h>

static std::shared_ptr<Session> session;
static std::mutex session_lock, window_lock;
static std::mutex sound_lock;      // held only while programs are changed
static Session* sounding;
static ANativeWindow* window;
static AAudioStream* stream;

static std::shared_ptr<Session> now() { std::lock_guard g(session_lock); return session; }

// ---- Picture: a thread that copies each new frame to the window. Android does the scaling.
static void draw(const Session::Frame& f) {
    std::lock_guard g(window_lock);
    if (!window || !f.width) return;
    ANativeWindow_setBuffersGeometry(window, int(f.width), int(f.height), WINDOW_FORMAT_RGBX_8888);
    ANativeWindow_Buffer b;
    if (ANativeWindow_lock(window, &b, nullptr)) return;
    u32 w = std::min<u32>(f.width, u32(b.width)), h = std::min<u32>(f.height, u32(b.height));
    for (u32 y = 0; y < h; y++) std::memcpy(static_cast<u32*>(b.bits) + size_t(y) * size_t(b.stride), &f.pixels[size_t(y) * f.width], w * 4);
    ANativeWindow_unlockAndPost(window);
}
static std::mutex last_lock; static bool redraw = false;
static void draw_loop() {
    Session::Frame f;
    setpriority(PRIO_PROCESS, 0, -8);
    for (;;) {
        { std::unique_lock g(last_lock); if (redraw) { redraw = false; g.unlock(); draw(f); } } // a new window: the same picture
        if (auto s = now()) { if (s->next_frame(f, 100)) draw(f); else if (s->state() != Session::State::Running) std::this_thread::sleep_for(std::chrono::milliseconds(50)); }
        else std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
}

// ---- Sound
static std::atomic<bool> audio_lost{false};
static aaudio_data_callback_result_t on_audio(AAudioStream*, void*, void* data, int32_t frames) {
    auto out = static_cast<float*>(data);
    // If a program is being changed this very moment, silence will do: never wait here.
    std::unique_lock g(sound_lock, std::try_to_lock);
    if (g && sounding) sounding->sound(out, u32(frames)); else std::fill(out, out + frames * 2, 0.f);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}
static void close_audio() { if (stream) { AAudioStream_requestStop(stream); AAudioStream_close(stream); stream = nullptr; } }
static void open_audio() {
    close_audio(); audio_lost = false;
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return;
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT); AAudioStreamBuilder_setChannelCount(b, 2); AAudioStreamBuilder_setSampleRate(b, Mixer::RATE);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY); AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setDataCallback(b, on_audio, nullptr);
    AAudioStreamBuilder_setErrorCallback(b, [](AAudioStream*, void*, aaudio_result_t) { audio_lost = true; }, nullptr); // headphones in or out
    if (AAudioStreamBuilder_openStream(b, &stream) == AAUDIO_OK) { AAudioStream_setBufferSizeInFrames(stream, AAudioStream_getFramesPerBurst(stream) * 3); AAudioStream_requestStart(stream); } else stream = nullptr;
    AAudioStreamBuilder_delete(b);
}

// ---- Speed. Android 13 and later can be told how long each frame's work takes and how long it should,
// and sets the processor's speed by it. We ask for half a frame, so there's room for a heavier one.
static void report_work(u64 us) {
    struct Hints { void* (*manager)(); void* (*create)(void*, const int32_t*, size_t, int64_t); int (*report)(void*, int64_t); void (*close)(void*); };
    static const Hints h = [] {
        Hints x{}; void* l = dlopen("libandroid.so", RTLD_NOW); if (!l) return x;
        x.manager = reinterpret_cast<decltype(x.manager)>(dlsym(l, "APerformanceHint_getManager"));
        x.create = reinterpret_cast<decltype(x.create)>(dlsym(l, "APerformanceHint_createSession"));
        x.report = reinterpret_cast<decltype(x.report)>(dlsym(l, "APerformanceHint_reportActualWorkDuration"));
        x.close = reinterpret_cast<decltype(x.close)>(dlsym(l, "APerformanceHint_closeSession"));
        if (!x.manager || !x.create || !x.report || !x.close) x = {};
        return x;
    }();
    struct Holder { void* s = nullptr; ~Holder() { if (s) h.close(s); } };
    thread_local Holder t; // (one machine, one thread)
    if (!us) {
        setpriority(PRIO_PROCESS, 0, -8);
        if (h.manager) if (void* m = h.manager()) { int32_t id = gettid(); t.s = h.create(m, &id, 1, 8000000); }
        logf(Log::Info, "performance hints: %s", t.s ? "yes" : "no");
    } else if (t.s) h.report(t.s, int64_t(us) * 1000);
}

// ---- Calls from Kotlin
static std::string str(JNIEnv* e, jstring s) { const char* c = e->GetStringUTFChars(s, nullptr); std::string r = c ? c : ""; if (c) e->ReleaseStringUTFChars(s, c); return r; }
// Programs print bytes; Java strings want well-formed text.
static jstring java(JNIEnv* e, const std::string& s) { std::u16string u; for (unsigned char c : s) u += c < 128 ? char16_t(c) : u'?'; return e->NewString(reinterpret_cast<const jchar*>(u.data()), jsize(u.size())); }
static void replace(std::shared_ptr<Session> next) {
    std::shared_ptr<Session> old;
    { std::lock_guard g(sound_lock); sounding = next.get(); }
    { std::lock_guard g(session_lock); old = std::move(session); session = std::move(next); }
    // Taken apart here and nowhere else, so that it's gone before another starts.
    while (old && old.use_count() > 1) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

// What happened in the last program to run, in VitaminK/log.txt
static std::mutex log_lock; static FILE* log_file = nullptr; static int log_lines = 0; static std::chrono::steady_clock::time_point log_start;
#ifndef BUILD_NUMBER
#define BUILD_NUMBER 0
#endif

#define FN(ret, name) extern "C" JNIEXPORT ret JNICALL Java_uk_kilobyte_vitamink_Native_##name
FN(jstring, start)(JNIEnv* e, jobject, jstring path, jstring data) {
    static std::once_flag once;
    std::call_once(once, [] {
        g_log_level = Log::Info;
        g_log_sink = [](Log l, const std::string& s) { __android_log_write(l == Log::Error ? ANDROID_LOG_ERROR : l == Log::Warn ? ANDROID_LOG_WARN : ANDROID_LOG_INFO, "VitaminK", s.c_str());
            std::lock_guard g(log_lock); if (log_file && log_lines++ < 20000) { fprintf(log_file, "%8.2f  %s%s\n", double(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - log_start).count()) / 1000, l == Log::Error ? "ERROR " : l == Log::Warn ? "NOTE " : "", s.c_str()); fflush(log_file); } };
        std::thread(draw_loop).detach();
    });
    replace(nullptr);
    { std::lock_guard g(log_lock); if (log_file) fclose(log_file); log_file = fopen((str(e, data) + "/log.txt").c_str(), "w"); log_start = std::chrono::steady_clock::now(); log_lines = 0; }
    logf(Log::Info, "VitaminK, build 0.1.%d; %s", BUILD_NUMBER, str(e, path).c_str());
    try { replace(std::make_shared<Session>(str(e, path), str(e, data), report_work)); }
    catch (const std::exception& x) { logf(Log::Error, "%s", x.what()); return java(e, x.what()); }
    if (!stream || audio_lost) open_audio();
    return java(e, "");
}
FN(jstring, imported)(JNIEnv* e, jobject, jstring data) { try { return java(e, imported(str(e, data))); } catch (const std::exception& x) { return java(e, x.what()); } }
FN(jstring, importFrom)(JNIEnv* e, jobject, jstring from, jstring data) { try { return java(e, import_folder(str(e, from), str(e, data))); } catch (const std::exception& x) { return java(e, std::string("That didn't work: ") + x.what()); } }
// Adding a game. The answer is its number (nothing: that didn't work; ?: say which game it is), whether it's ready to play, where it is, and what to say, with nothing (0) between.
static Adding adding;
FN(jstring, addGame)(JNIEnv* e, jobject, jstring from, jstring data, jstring id) {
    adding.done = adding.all = 0; adding.stop = false; std::string f = str(e, from); logf(Log::Info, "adding %s", f.c_str());
    Added r; try { r = add_game(f, str(e, data), str(e, id), adding); } catch (const std::exception& x) { r.text = x.what(); }
    std::string s = r.which ? "?" : r.id; for (const std::string& x : {std::string(r.ready ? "1" : ""), r.path, r.text}) { s += '\0'; s += x; } return java(e, s);
}
FN(jfloat, addProgress)(JNIEnv*, jobject) { u64 a = adding.all; return a ? jfloat(double(adding.done) / double(a)) : 0; }
// The Vita's own files, over the network. A list is a line each: d or f, its size, its name; or ! and what's wrong.
FN(jstring, vitaList)(JNIEnv* e, jobject, jstring address, jstring path) {
    std::string s; try { for (auto& r : vita_list(str(e, address), str(e, path))) s += fmt("%c\t%llu\t", r.folder ? 'd' : 'f', static_cast<unsigned long long>(r.size)) + r.name + "\n"; } catch (const std::exception& x) { s = std::string("!") + x.what(); } return java(e, s);
}
FN(jstring, vitaFetch)(JNIEnv* e, jobject, jstring address, jstring path, jstring data) { // nothing if it went well
    adding.done = adding.all = 0; adding.stop = false; std::string p = str(e, path); logf(Log::Info, "fetching %s", p.c_str());
    try { vita_fetch(str(e, address), p, str(e, data), adding); } catch (const std::exception& x) { return java(e, x.what()); } return java(e, "");
}
FN(jlong, addDone)(JNIEnv*, jobject) { return jlong(adding.done.load()); }
FN(jlong, addAll)(JNIEnv*, jobject) { return jlong(adding.all.load()); }
FN(void, addStop)(JNIEnv*, jobject) { adding.stop = true; }
FN(void, stop)(JNIEnv*, jobject) { replace(nullptr); close_audio(); }
FN(void, pause)(JNIEnv*, jobject, jboolean on) {
    if (auto s = now()) s->pause(on);
    if (on) { if (stream) AAudioStream_requestPause(stream); } else if (now()) { if (!stream || audio_lost) open_audio(); else AAudioStream_requestStart(stream); }
}
FN(void, buttons)(JNIEnv*, jobject, jint b, jint lx, jint ly, jint rx, jint ry) { if (auto s = now()) s->buttons(u32(b), u8(lx), u8(ly), u8(rx), u8(ry)); }
FN(void, touch)(JNIEnv* e, jobject, jint panel, jintArray a) { // id, x, y; and again
    std::vector<jint> v(size_t(e->GetArrayLength(a))); e->GetIntArrayRegion(a, 0, jsize(v.size()), v.data());
    std::vector<Input::Touch> t; for (size_t i = 0; i + 2 < v.size(); i += 3) t.push_back({u8(v[i]), i16(v[i + 1]), i16(v[i + 2])});
    if (auto s = now()) s->touch(panel, std::move(t));
}
FN(void, tilt)(JNIEnv*, jobject, jfloat x, jfloat y, jfloat z, jfloat rx, jfloat ry, jfloat rz) { const float a[3] = {x, y, z}, g[3] = {rx, ry, rz}; if (auto s = now()) s->tilt(a, g); }
FN(void, language)(JNIEnv*, jobject, jint l) { g_language = l; }
FN(void, surface)(JNIEnv* e, jobject, jobject surface) {
    { std::lock_guard g(window_lock);
      if (window) ANativeWindow_release(window);
      window = surface ? ANativeWindow_fromSurface(e, surface) : nullptr; }
    if (surface) { std::lock_guard g(last_lock); redraw = true; }
}
FN(jint, state)(JNIEnv*, jobject) { auto s = now(); return s ? jint(s->state()) : -1; }
FN(jstring, title)(JNIEnv* e, jobject) { auto s = now(); return java(e, s ? s->title() : ""); }
FN(jstring, ending)(JNIEnv* e, jobject) { auto s = now(); return java(e, s ? s->ending() : ""); }
FN(jstring, printed)(JNIEnv* e, jobject) { auto s = now(); return java(e, s ? s->printed() : ""); }
FN(jstring, missing)(JNIEnv* e, jobject) { std::string r; if (auto s = now()) for (auto& n : s->missing()) r += n + "\n"; return java(e, r); }
FN(jstring, problems)(JNIEnv* e, jobject) { std::string r; if (auto s = now()) for (auto& n : s->problems()) r += n + "\n"; return java(e, r); }
FN(jstring, page)(JNIEnv* e, jobject) { auto s = now(); return java(e, s ? s->page() : ""); }
// What the program's asking, as UTF-8, with a zero between each part.
FN(jbyteArray, dialog)(JNIEnv* e, jobject) {
    auto s = now(); if (!s) return nullptr;
    Dialog d = s->dialog(); if (!d.kind) return nullptr;
    std::string r = std::to_string(d.id); auto add = [&r](const std::string& x) { r += '\0'; r += x; };
    add(d.kind == Dialog::Keyboard ? "keyboard" : "message"); add(d.title); add(d.text); add(std::to_string(d.progress)); add(std::to_string(d.max)); add(std::to_string(d.input)); add(d.password ? "1" : "0"); add(d.multiline ? "1" : "0");
    for (auto& b : d.buttons) add(b);
    jbyteArray a = e->NewByteArray(jsize(r.size())); if (a) e->SetByteArrayRegion(a, 0, jsize(r.size()), reinterpret_cast<const jbyte*>(r.data())); return a;
}
FN(void, answer)(JNIEnv* e, jobject, jlong id, jint button, jbyteArray text) {
    std::string t(size_t(e->GetArrayLength(text)), 0); e->GetByteArrayRegion(text, 0, jsize(t.size()), reinterpret_cast<jbyte*>(t.data()));
    if (auto s = now()) s->answer(u64(id), button, t);
}
FN(jfloat, fps)(JNIEnv*, jobject) { auto s = now(); return s ? s->fps() : 0; }
FN(jfloat, load)(JNIEnv*, jobject) { auto s = now(); return s ? s->load() : 0; }
