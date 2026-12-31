// SPDX-License-Identifier: GPL-3.0-or-later
// Drawing on a thread of its own. The machine's thread puts what's asked for in a queue and carries on with the program.
// What the program may change straight away is copied; the rest (vertices, textures, uniform buffers) it leaves alone
// until it hears that the scene's finished, as it has to on a Vita.
#include "apart.h"
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <utility>
#ifdef __ANDROID__
#include <sys/resource.h>
#endif

namespace gxm {
class Apart final : public Renderer {
    enum Kind : u32 { Wrap, Begin, Paint, End, Show, Tell, Look, Forget };
    struct Head { u32 kind, size; };
    struct Range { u32 at, n, w, h, pitch; };
    struct Painting { Draw d; State state; Texture vertex_textures[16]; u32 vertex_blocks[16], fragment_blocks[16], vertex_n, fragment_n; bool has_vt, has_vb, has_fb; }; // then the two lots of uniforms
    static constexpr size_t ROOM = 48 << 20;
public:
    Apart(Memory& m, std::unique_ptr<Renderer> r) : mem_(m), r_(std::move(r)), queue_(ROOM) {
        inner_look_ = m.on_guarded; inner_forget_ = m.on_release;
        m.on_guarded = [this](u32 at, u32 n) { if (std::this_thread::get_id() == id_) return inner_look_(at, n); push(Look, Range{at, n, 0, 0, 0}); settle(); };
        m.on_release = [this](u32 at, u32 n) { push(Forget, Range{at, n, 0, 0, 0}); settle(); };
        thread_ = std::thread([this] { run(); }); while (!going_) std::this_thread::yield();
    }
    ~Apart() override { settle(); quit_ = true; wake(); thread_.join(); mem_.on_guarded = inner_look_; mem_.on_release = inner_forget_; }
    void begin(const Scene& s) override { scene_ = s; push(Begin, s); }
    void draw(const Draw& d) override {
        r_->soon(scene_, d);
        Painting p; p.d = d; p.state = *d.state; p.has_vt = d.vertex_textures; p.has_vb = d.vertex_blocks; p.has_fb = d.fragment_blocks;
        if (p.has_vt) std::memcpy(p.vertex_textures, d.vertex_textures, sizeof p.vertex_textures);
        if (p.has_vb) std::memcpy(p.vertex_blocks, d.vertex_blocks, 14 * 4);
        if (p.has_fb) std::memcpy(p.fragment_blocks, d.fragment_blocks, 14 * 4);
        p.vertex_n = d.vertex_uniforms ? d.vp->code->default_uniforms * 4 : 0; p.fragment_n = d.fragment_uniforms ? d.fp->code->default_uniforms * 4 : 0;
        if (!mem_.valid(d.vertex_uniforms, p.vertex_n)) p.vertex_n = 0;
        if (!mem_.valid(d.fragment_uniforms, p.fragment_n)) p.fragment_n = 0;
        u8* to = reserve(Paint, sizeof p + p.vertex_n + p.fragment_n); std::memcpy(to, &p, sizeof p); to += sizeof p;
        if (p.vertex_n) std::memcpy(to, mem_.base() + d.vertex_uniforms, p.vertex_n);
        if (p.fragment_n) std::memcpy(to + p.vertex_n, mem_.base() + d.fragment_uniforms, p.fragment_n);
        publish();
    }
    void end() override { push(End, 0u); }
    void show(u32 base, u32 w, u32 h, u32 pitch) override { push(Show, Range{base, 0, w, h, pitch}); }
    void tell(u32 addr, u32 value) override { push(Tell, Range{addr, value, 0, 0, 0}); }
    bool showing() const override { return r_->showing(); }
    bool shown(std::vector<u32>& px, u32& w, u32& h) override { return r_->shown(px, w, h); }
    std::string device() const override { return r_->device(); }
    std::string report() override { const u64 b = busy_us_.load(), was = std::exchange(busy_then_, b); return r_->report() + fmt("; drawing took %.1f ms", double(b - was) / 1000); }
    u64 asked() const override { return in_.load(std::memory_order_relaxed); }
    u64 finished() const override { return out_.load(std::memory_order_acquire); }
    void settle() override {
        push(Tell, Range{0, 0, 0, 0, 0}); // (that brings in what's still on its way)
        const u64 to = in_; if (out_ >= to || std::this_thread::get_id() == id_) return;
        wake(); std::unique_lock g(lock_); done_.wait(g, [&] { return out_.load() >= to; });
    }
private:
    // The queue: one long piece of memory, round and round. `in_` and `out_` only ever grow.
    u8* reserve(Kind k, size_t n) {
        n = (n + sizeof(Head) + 15) & ~size_t(15); size_t at = size_t(in_ % ROOM); if (n > ROOM / 4) throw Error("far too much to draw at once");
        const size_t whole = at + n > ROOM ? ROOM - at + n : n;
        if (in_ + whole - out_ > ROOM - 64) { const u64 want = in_ + whole - (ROOM - 64); wake(); std::unique_lock g(lock_); done_.wait(g, [&] { return out_.load() >= want; }); }
        if (at + n > ROOM) { Head h{Wrap, u32(ROOM - at)}; std::memcpy(&queue_[at], &h, sizeof h); at = 0; }
        Head h{k, u32(n)}; std::memcpy(&queue_[at], &h, sizeof h); size_ = whole; return &queue_[at + sizeof h];
    }
    void publish() { in_.store(in_ + size_); if (asleep_.load()) wake(); }
    template <class T> void push(Kind k, const T& t) { std::memcpy(reserve(k, sizeof t), &t, sizeof t); publish(); }
    void wake() { { std::lock_guard g(lock_); } more_.notify_one(); }
    void run() {
#ifdef __ANDROID__
        setpriority(PRIO_PROCESS, 0, -8);
#endif
        id_ = std::this_thread::get_id(); mem_.watch(); going_ = true; using clock = std::chrono::steady_clock;
        for (;;) {
            if (in_.load() == out_.load()) { // stay up for a moment, as there's usually more
                const auto until = clock::now() + std::chrono::microseconds(60); while (in_.load() == out_.load() && !quit_ && clock::now() < until) std::this_thread::yield();
                if (in_.load() == out_.load()) { std::unique_lock g(lock_); asleep_ = true; more_.wait(g, [&] { return quit_ || in_.load() != out_.load(); }); asleep_ = false; if (in_.load() == out_.load()) return; }
            }
            auto from = clock::now(); auto count = [&] { const auto t = clock::now(); busy_us_ += u64(std::chrono::duration_cast<std::chrono::microseconds>(t - from).count()); from = t; };
            while (in_.load(std::memory_order_acquire) != out_.load(std::memory_order_relaxed)) {
                const size_t at = size_t(out_ % ROOM); Head h; std::memcpy(&h, &queue_[at], sizeof h);
                if (h.kind != Wrap) try { act(Kind(h.kind), &queue_[at + sizeof h]); } catch (const std::exception& e) { logf(Log::Error, "drawing: %s", e.what()); }
                if (h.kind == End || h.kind == Show) count();
                { std::lock_guard g(lock_); out_.store(out_ + h.size); } done_.notify_all();
            }
            count();
        }
    }
    void act(Kind k, const u8* p) {
        Range r{}; if (k == Show || k == Tell || k == Look || k == Forget) std::memcpy(&r, p, sizeof r);
        switch (k) {
        case Begin: { Scene s; std::memcpy(&s, p, sizeof s); return r_->begin(s); }
        case Paint: {
            Painting x; std::memcpy(&x, p, sizeof x); x.d.state = &x.state; x.d.vertex_textures = x.has_vt ? x.vertex_textures : nullptr; x.d.vertex_blocks = x.has_vb ? x.vertex_blocks : nullptr; x.d.fragment_blocks = x.has_fb ? x.fragment_blocks : nullptr;
            x.d.vertex_data = x.vertex_n ? p + sizeof x : nullptr; x.d.fragment_data = x.fragment_n ? p + sizeof x + x.vertex_n : nullptr; return r_->draw(x.d); }
        case End: return r_->end();
        case Show: return r_->show(r.at, r.w, r.h, r.pitch);
        case Tell: return r_->tell(r.at, r.n);
        case Look: return inner_look_(r.at, r.n);
        case Forget: return inner_forget_(r.at, r.n);
        default: return;
        }
    }
    Memory& mem_; std::unique_ptr<Renderer> r_; std::function<void(u32, u32)> inner_look_, inner_forget_;
    Bytes queue_; std::atomic<u64> in_{0}, out_{0}, busy_us_{0}; u64 busy_then_ = 0; size_t size_ = 0; Scene scene_;
    std::mutex lock_; std::condition_variable more_, done_; std::atomic<bool> asleep_{false}, quit_{false}, going_{false}; std::thread thread_; std::thread::id id_;
};
std::unique_ptr<Renderer> put_apart(Memory& m, std::unique_ptr<Renderer> r) { return std::make_unique<Apart>(m, std::move(r)); }
}
