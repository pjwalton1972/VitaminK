// SPDX-License-Identifier: GPL-3.0-or-later
#include "film.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <chrono>
#include <cstring>
#include <deque>
#include <tuple>
#include <unistd.h>
#include <deque>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#ifdef __ANDROID__
#include <media/NdkMediaCodec.h>
#else
#include <dlfcn.h>
#endif

namespace film {
namespace {
// ---- The file
struct Sample { u64 pos; u32 size; i64 at; bool key; };
struct Stream { Track track; std::vector<Sample> samples; i64 length = 0; u32 length_size = 4; };
struct Reader {
    const Bytes& b; size_t at, end;
    u32 n(u32 k) { u32 v = 0; while (k--) v = v << 8 | (at < end ? b[at] : 0), at++; return v; }
    u64 n64() { u64 h = n(4); return h << 32 | n(4); }
    // The boxes inside, each with a reader of its own
    template <class F> void boxes(F f) { while (at + 8 <= end) { size_t from = at; u64 size = n(4); u32 name = n(4); if (size == 1) size = n64(); if (!size) size = end - from; if (size < at - from || from + size > end) break; f(name, Reader{b, at, size_t(from + size)}); at = size_t(from + size); } }
};
constexpr u32 four(const char (&s)[5]) { return u32(u8(s[0])) << 24 | u32(u8(s[1])) << 16 | u32(u8(s[2])) << 8 | u8(s[3]); }

void sound_config(Reader r, Track& t) { // the "esds" box: descriptions inside descriptions; the one we want is number 5
    r.n(4);
    while (r.at < r.end) {
        u32 tag = r.n(1), size = 0, c; do { c = r.n(1); size = size << 7 | (c & 127); } while (c & 128 && r.at < r.end);
        if (tag == 3) { r.n(2); u32 f = r.n(1); if (f & 128) r.n(2); if (f & 64) r.at += r.n(1); if (f & 32) r.n(2); }
        else if (tag == 4) r.at += 13;
        else { if (tag == 5 && r.at + size <= r.end) t.config.assign(r.b.begin() + long(r.at), r.b.begin() + long(r.at + size)); r.at += size; }
    }
}
bool read_track(Reader trak, u32 film_scale, Stream& s) {
    u32 kind = 0, scale = 1; i64 skip = 0, wait = 0; u64 length = 0; std::vector<u32> sizes; std::vector<u64> chunks; std::set<u32> keys; bool all_keys = true;
    std::vector<std::array<u32, 2>> times, shifts, per; bool known = false;
    auto pairs = [](Reader& r, auto& v, u32 extra) { r.n(4); u32 k = r.n(4); for (u32 i = 0; i < k && r.at < r.end; i++) { u32 a = r.n(4), b = r.n(4); v.push_back({a, b}); r.at += extra; } };
    std::function<void(u32, Reader)> box = [&](u32 name, Reader r) {
        switch (name) {
        case four("mdia"): case four("minf"): case four("stbl"): case four("edts"): return r.boxes(box);
        case four("elst"): { u32 v = r.n(4) >> 24, k = r.n(4); for (u32 i = 0; i < k && r.at < r.end; i++) { u64 d = v ? r.n64() : r.n(4); i64 m = v ? i64(r.n64()) : i32(r.n(4)); r.n(4); if (m < 0) wait += i64(d); else { skip = m; break; } } return; }
        case four("mdhd"): { u32 v = r.n(4) >> 24; r.at += v ? 16 : 8; scale = std::max(1u, r.n(4)); length = v ? r.n64() : r.n(4); return; }
        case four("hdlr"): r.n(4); r.n(4); { const u32 k = r.n(4); if (k == four("vide") || k == four("soun")) kind = k; } return; // (others, for the older kind of file, can come later)
        case four("stsd"): r.n(4); r.n(4); r.boxes([&](u32 what, Reader e) {
            if (known) return;
            if (what == four("avc1") || what == four("avc3")) {
                e.at += 24; s.track.video = true; s.track.width = e.n(2); s.track.height = e.n(2); e.at += 50;
                e.boxes([&](u32 n2, Reader c) { if (n2 != four("avcC")) return; c.n(4); s.length_size = (c.n(1) & 3) + 1; for (auto* to : {&s.track.sps, &s.track.pps}) { u32 k = c.n(1) & (to == &s.track.sps ? 31 : 255); while (k-- && c.at < c.end) { u32 z = c.n(2); if (c.at + z > c.end) return; to->insert(to->end(), {0, 0, 0, 1}); to->insert(to->end(), c.b.begin() + long(c.at), c.b.begin() + long(c.at + z)); c.at += z; } } known = true; });
            } else if (what == four("mp4a")) {
                e.at += 8; u32 v = e.n(2); e.at += 6; s.track.channels = e.n(2); e.at += 6; s.track.rate = e.n(4) >> 16; if (v == 1) e.at += 16;
                e.boxes([&](u32 n2, Reader c) { if (n2 == four("esds")) { sound_config(c, s.track); known = s.track.config.size() >= 2; } }); } });
            return;
        case four("stts"): return pairs(r, times, 0); case four("ctts"): return pairs(r, shifts, 0); case four("stsc"): return pairs(r, per, 4);
        case four("stss"): { all_keys = false; r.n(4); u32 k = r.n(4); while (k-- && r.at < r.end) keys.insert(r.n(4) - 1); return; }
        case four("stsz"): { r.n(4); u32 one = r.n(4), k = r.n(4); for (u32 i = 0; i < k && (one || r.at < r.end); i++) sizes.push_back(one ? one : r.n(4)); return; }
        case four("stco"): { r.n(4); u32 k = r.n(4); while (k-- && r.at < r.end) chunks.push_back(r.n(4)); return; }
        case four("co64"): { r.n(4); u32 k = r.n(4); while (k-- && r.at < r.end) chunks.push_back(r.n64()); return; }
        } };
    trak.boxes(box);
    if (!known || (kind != four("vide") && kind != four("soun")) || per.empty()) return false;
    u32 n = 0, ti = 0, tn = 0, si = 0, sn = 0; i64 at = 0;
    for (u32 c = 0, p = 0; c < chunks.size() && n < sizes.size(); c++) {
        while (p + 1 < per.size() && per[p + 1][0] <= c + 1) p++;
        u64 pos = chunks[c];
        for (u32 k = 0; k < per[p][1] && n < sizes.size(); k++, n++) {
            while (ti < times.size() && tn >= times[ti][0]) { ti++; tn = 0; }
            while (si < shifts.size() && sn >= shifts[si][0]) { si++; sn = 0; }
            i64 shown = at + (si < shifts.size() ? i32(shifts[si][1]) : 0) - skip;
            s.samples.push_back({pos, sizes[n], i64(double(shown) * 1e6 / scale + double(wait) * 1e6 / film_scale), all_keys || keys.count(n) != 0});
            pos += sizes[n]; if (ti < times.size()) at += times[ti][1]; tn++; sn++;
        }
    }
    s.length = i64(double(i64(length) - skip) * 1e6 / scale); return !s.samples.empty();
}

// ---- Playing: a thread for each stream keeps a few pieces ready
struct Lane {
    Stream s; bool on = false; std::thread worker; std::mutex m; std::condition_variable change; std::deque<Picture> pictures; std::deque<Sound> sounds; bool quit = false, done = false;
    size_t ready() const { return s.track.video ? pictures.size() : sounds.size(); }
};
class Mp4 final : public Player, public Pieces {
public:
    explicit Mp4(std::shared_ptr<Vfs::File> f) : file_(std::move(f)) {
        u64 at = 0, size = file_->info.size; Bytes moov;
        while (at + 8 <= size) {
            Bytes h(16); if (!read(at, h.data(), u32(std::min<u64>(16, size - at)))) break;
            Reader r{h, 0, 16}; u64 n = r.n(4); u32 name = r.n(4); if (n == 1) n = r.n64(); if (!n) n = size - at;
            if (n < 8) break;
            if (name == four("moov")) { if (n > (64 << 20) || at + n > size) break; moov.resize(size_t(n)); if (!read(at, moov.data(), u32(n))) moov.clear(); break; }
            at += n;
        }
        if (moov.empty()) throw Error("it isn't an MP4 film");
        u32 scale = 1000; Reader all{moov, 8, moov.size()};
        all.boxes([&](u32 name, Reader r) {
            if (name == four("mvhd")) { u32 v = r.n(4) >> 24; r.at += v ? 16 : 8; scale = std::max(1u, r.n(4)); }
            if (name == four("trak")) { Stream s; if (read_track(r, scale, s)) { Lane& l = lane_[s.track.video ? 0 : 1]; if (l.s.samples.empty()) l.s = std::move(s); } } });
        const Track &v = lane_[0].s.track, &a = lane_[1].s.track; info_ = {v.video, !lane_[1].s.samples.empty(), v.width, v.height, a.rate, a.channels, u64(std::max(lane_[0].s.length, lane_[1].s.length) / 1000)};
        if (!info_.video && !info_.audio) throw Error("it has no H.264 pictures or AAC sound");
        length_ = i64(info_.length_ms) * 1000;
    }
    ~Mp4() override { halt(); }
    const Info& info() const override { return info_; }
    const Track& track(bool video) const override { return lane_[video ? 0 : 1].s.track; }
    const std::vector<Piece>& all() const override {
        if (pieces_.empty()) { for (int i = 0; i < 2; i++) for (auto& x : lane_[i].s.samples) pieces_.push_back({!i, x.key, x.at, x.pos, x.size}); std::stable_sort(pieces_.begin(), pieces_.end(), [](auto& a, auto& b) { return a.pos < b.pos; }); }
        return pieces_; }
    Bytes get(const Piece& p) override { Bytes b; pack(lane_[p.video ? 0 : 1].s, {p.pos, p.size, p.at_us, p.key}, p.key, b); return b; }
    void enable(bool video, bool audio) override { lane_[0].on = video && info_.video; lane_[1].on = audio && info_.audio; }
    void start(i64 from, bool looping) override {
        halt(); looping_ = looping;
        for (Lane& l : lane_) if (l.on) { l.quit = l.done = false; l.pictures.clear(); l.sounds.clear(); l.worker = std::thread([this, &l, from] { std::string bad; try { run(l, from); } catch (const std::exception& e) { bad = e.what(); } if (!bad.empty()) { std::lock_guard g(trouble_lock_); trouble_ = bad; } std::lock_guard g(l.m); l.done = true; l.change.notify_all(); }); }
    }
    bool picture(i64 now, Picture& out) override {
        Lane& l = lane_[0]; if (!l.on) return false;
        std::unique_lock g(l.m); bool any = false;
        for (;;) { // the last one that's due: any before it are too late to be seen
            if (!any || l.ready()) wait_for(l, g);
            if (!l.ready() || l.pictures.front().at_us > now) return any;
            out = std::move(l.pictures.front()); l.pictures.pop_front(); any = true; l.change.notify_all();
            if (!l.ready() && !l.done) return true;
        }
    }
    bool sound(i64 now, Sound& out) override {
        Lane& l = lane_[1]; if (!l.on) return false;
        std::unique_lock g(l.m); wait_for(l, g); if (!l.ready() || l.sounds.front().at_us > now + 100000) return false;
        out = std::move(l.sounds.front()); l.sounds.pop_front(); l.change.notify_all(); return true;
    }
    bool over(i64 now) override {
        if (looping_) return false;
        for (Lane& l : lane_) if (l.on) { std::lock_guard g(l.m); if (!l.done || l.ready()) return false; }
        return now >= length_ || !(lane_[0].on || lane_[1].on) || failed_;
    }
    std::string trouble() override { std::lock_guard g(trouble_lock_); if (!trouble_.empty()) failed_ = true; return std::exchange(trouble_, {}); }
private:
    static void wait_for(Lane& l, std::unique_lock<std::mutex>& g) { l.change.wait_for(g, std::chrono::milliseconds(1000), [&] { return l.ready() || l.done; }); }
    bool read(u64 at, u8* to, u32 n) {
        std::lock_guard g(file_lock_);
        if (!file_->f) { if (at + n > file_->bytes.size()) return false; std::memcpy(to, file_->bytes.data() + at, n); return true; }
        return !fseeko(file_->f, off_t(at), SEEK_SET) && fread(to, 1, n, file_->f) == n;
    }
    void halt() { for (Lane& l : lane_) { { std::lock_guard g(l.m); l.quit = true; l.change.notify_all(); } if (l.worker.joinable()) l.worker.join(); } }
    // One stream's thread
    void run(Lane& l, i64 from) {
        const Stream& s = l.s; const size_t room = s.track.video ? 4 : 12; i64 base = 0; bool again;
        do {
            again = false; auto d = make_decoder(s.track); size_t next = 0;
            for (size_t i = 0; i < s.samples.size(); i++) if (s.samples[i].key && s.samples[i].at <= from) next = i;
            bool ended = false, have = false; Bytes data; i64 at = 0;
            while (!ended) {
                { std::lock_guard g(l.m); if (l.quit) return; }
                if (!have && next <= s.samples.size()) {
                    data.clear(); have = true;
                    if (next < s.samples.size()) { const Sample& x = s.samples[next]; at = x.at; pack(s, x, next == 0 || x.key, data); }
                    next++;
                }
                if (have && d->send(data, at)) have = false;
                for (;;) {
                    Picture p; Sound a; auto got = d->take(&p, &a); if (got == Decoder::End) ended = true;
                    if (got != Decoder::Something) break;
                    i64& t = s.track.video ? p.at_us : a.at_us; if (t < from - (s.track.video ? 1000 : 20000)) continue;
                    t += base; std::unique_lock g(l.m); l.change.wait(g, [&] { return l.quit || l.ready() < room; }); if (l.quit) return;
                    if (s.track.video) l.pictures.push_back(std::move(p)); else l.sounds.push_back(std::move(a));
                    l.change.notify_all();
                }
            }
            if (looping_) { again = true; base += length_; from = 0; }
        } while (again);
    }
    void pack(const Stream& s, const Sample& x, bool key, Bytes& out) {
        Bytes raw(x.size); if (!read(x.pos, raw.data(), x.size)) throw Error("the film's file ends too soon");
        if (!s.track.video) { out = std::move(raw); return; }
        if (key) { out = s.track.sps; out.insert(out.end(), s.track.pps.begin(), s.track.pps.end()); }
        for (size_t at = 0; at + s.length_size <= raw.size();) { size_t n = 0; for (u32 i = 0; i < s.length_size; i++) n = n << 8 | raw[at++]; n = std::min(n, raw.size() - at); out.insert(out.end(), {0, 0, 0, 1}); out.insert(out.end(), raw.begin() + long(at), raw.begin() + long(at + n)); at += n; }
    }
    std::shared_ptr<Vfs::File> file_; std::mutex file_lock_, trouble_lock_; std::string trouble_; Lane lane_[2]; Info info_; i64 length_ = 0; std::atomic<bool> looping_{false}; bool failed_ = false; mutable std::vector<Piece> pieces_;
};

#ifndef __ANDROID__
// ---- FFmpeg's library, by its long-settled functions and the starts of two of its structures
struct Packet { void* buf; i64 pts, dts; u8* data; int size; };
struct Frame { u8* data[8]; int line[8]; u8** more; int width, height, samples, format; };
struct Lib {
    void *codec = nullptr, *util = nullptr;
    void* (*find)(int); void* (*alloc)(void*); int (*open)(void*, void*, void**); void (*close)(void**); Packet* (*packet)(); void (*packet_free)(Packet**); int (*fill)(Packet*, int); void (*unref)(Packet*); int (*send)(void*, const Packet*); int (*receive)(void*, Frame*); Frame* (*frame)(); void (*frame_free)(Frame**); void (*quiet)(int);
    Lib() {
        for (int v = 63; v >= 58 && !codec; v--) codec = dlopen(fmt("libavcodec.so.%d", v).c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!codec) return;
        // (libavcodec brings its own libavutil with it, and a search in the first finds what's in the second)
        bool ok = true; auto get = [&](auto& f, const char* n) { f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(dlsym(codec, n)); if (!f) ok = false; };
        get(find, "avcodec_find_decoder"); get(alloc, "avcodec_alloc_context3"); get(open, "avcodec_open2"); get(close, "avcodec_free_context"); get(packet, "av_packet_alloc"); get(packet_free, "av_packet_free"); get(fill, "av_new_packet"); get(unref, "av_packet_unref");
        get(send, "avcodec_send_packet"); get(receive, "avcodec_receive_frame"); get(frame, "av_frame_alloc"); get(frame_free, "av_frame_free"); get(quiet, "av_log_set_level");
        if (!ok) codec = nullptr; else quiet(8);
    }
};
class Ffmpeg final : public Decoder {
public:
    explicit Ffmpeg(const Track& t) : t_(t) {
        static Lib one; if (!one.codec) throw Error("films need FFmpeg's libavcodec, which isn't installed"); l_ = &one;
        void* c = l_->find(t.video ? 27 : 86018); if (!c) throw Error("FFmpeg here can't decode this film");
        ctx_ = l_->alloc(c); if (!ctx_ || l_->open(ctx_, c, nullptr) < 0) { if (ctx_) l_->close(&ctx_); throw Error("FFmpeg can't start on this film"); }
        p_ = l_->packet(); f_ = l_->frame();
        if (!t.video) { u32 c0 = u32(t.config[0]) << 8 | t.config[1]; kind_ = c0 >> 11; rate_ = c0 >> 7 & 15; chans_ = c0 >> 3 & 15; }
    }
    ~Ffmpeg() override { l_->packet_free(&p_); l_->frame_free(&f_); l_->close(&ctx_); }
    bool send(const Bytes& d, i64 at) override {
        if (d.empty()) { l_->send(ctx_, nullptr); return true; }
        const u32 head = t_.video ? 0 : 7, n = u32(d.size()) + head; if (l_->fill(p_, int(n)) < 0) throw Error("out of memory");
        if (head) { const u8 h[7] = {0xFF, 0xF1, u8((kind_ - 1) << 6 | rate_ << 2 | chans_ >> 2), u8((chans_ & 3) << 6 | n >> 11), u8(n >> 3), u8((n & 7) << 5 | 31), 0xFC}; std::memcpy(p_->data, h, 7); } // a short heading, which says what the sound is
        std::memcpy(p_->data + head, d.data(), d.size()); int r = l_->send(ctx_, p_); l_->unref(p_); if (r == -EAGAIN) return false;
        times_.insert(at); return true;
    }
    Got take(Picture* p, Sound* s, u32) override {
        int r = l_->receive(ctx_, f_); if (r == -541478725) return End;
        if (r < 0) return Nothing; // (so far, or a piece that couldn't be decoded)
        i64 at = last_; if (!times_.empty()) { at = *times_.begin(); times_.erase(times_.begin()); } last_ = at; // they come out in the order they're shown
        if (t_.video) {
            const u32 w = t_.width, h = t_.height; if (u32(f_->width) < w || u32(f_->height) < h || (f_->format != 0 && f_->format != 12)) throw Error("this film's pictures are of a kind we don't handle");
            p->at_us = at; p->width = w; p->height = h; p->data.resize(size_t(w) * h * 3 / 2); u8* o = p->data.data();
            for (u32 y = 0; y < h; y++, o += w) std::memcpy(o, f_->data[0] + ptrdiff_t(y) * f_->line[0], w);
            for (u32 y = 0; y < h / 2; y++, o += w) { const u8 *u = f_->data[1] + ptrdiff_t(y) * f_->line[1], *v = f_->data[2] + ptrdiff_t(y) * f_->line[2]; for (u32 x = 0; x < w / 2; x++) { o[x * 2] = u[x]; o[x * 2 + 1] = v[x]; } }
        } else {
            if (f_->format != 8) throw Error("this film's sound is of a kind we don't handle");
            const u32 n = u32(f_->samples), c = std::min(t_.channels, 8u); s->at_us = at; s->data.resize(size_t(n) * c);
            for (u32 k = 0; k < c; k++) { const float* in = reinterpret_cast<const float*>(f_->data[k]); if (in) for (u32 i = 0; i < n; i++) s->data[i * c + k] = i16(std::clamp(in[i] * 32768.f, -32768.f, 32767.f)); }
        }
        return Something;
    }
private:
    Track t_; Lib* l_; void* ctx_ = nullptr; Packet* p_; Frame* f_; u32 kind_ = 2, rate_ = 3, chans_ = 2; std::multiset<i64> times_; i64 last_ = 0;
};
// For trying things as they are on a phone, whose decoders work by themselves, take a while, hold only so much, and find more sound in what's left over after a piece (VITAMINK_LATE=thousandths of a second for each piece)
class Late final : public Decoder {
public:
    Late(std::unique_ptr<Decoder> d, u32 ms) : d_(std::move(d)), each_(ms) {}
    bool send(const Bytes& b, i64 at) override { move_on(); if (in_.size() >= 4) { usleep(2000); move_on(); if (in_.size() >= 4) return false; } in_.push_back({b, at}); if (in_.size() == 1) due_ = std::max(due_, now() + each_ * 1000); return true; }
    Got take(Picture* p, Sound* s, u32 wait) override {
        const i64 until = now() + wait; for (move_on(); out_.empty() && now() < until; move_on()) usleep(200);
        if (out_.empty()) return Nothing;
        auto [got, a, b] = std::move(out_.front()); out_.pop_front(); if (p) *p = std::move(a); if (s) *s = std::move(b); return got;
    }
private:
    static i64 now() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
    void move_on() {
        while (!in_.empty() && out_.size() < 4 && now() >= due_) {
            if (!d_->send(in_.front().first, in_.front().second)) return;
            const size_t size = in_.front().first.size(); in_.pop_front(); due_ = std::max(due_, now() - 20000) + each_ * 1000; for (;;) { Picture p; Sound s; const Got g = d_->take(&p, &s); if (g == Nothing) break; const bool sound = !s.data.empty(); out_.emplace_back(g, std::move(p), std::move(s)); if (sound && size >= 1536) out_.push_back(out_.back()); if (g == End) break; }
        }
    }
    std::unique_ptr<Decoder> d_; i64 each_, due_ = 0; std::deque<std::pair<Bytes, i64>> in_; std::deque<std::tuple<Got, Picture, Sound>> out_;
};
#else
// ---- Android's own decoders
class Device final : public Decoder {
public:
    explicit Device(const Track& t) : t_(t) {
        const char* kind = t.video ? "video/avc" : "audio/mp4a-latm"; c_ = AMediaCodec_createDecoderByType(kind); if (!c_) throw Error("this device can't decode the film");
        AMediaFormat* f = AMediaFormat_new(); AMediaFormat_setString(f, "mime", kind);
        if (t.video) { AMediaFormat_setInt32(f, "width", i32(t.width)); AMediaFormat_setInt32(f, "height", i32(t.height)); AMediaFormat_setInt32(f, "color-format", 0x7F420888); AMediaFormat_setBuffer(f, "csd-0", t.sps.data(), t.sps.size()); AMediaFormat_setBuffer(f, "csd-1", t.pps.data(), t.pps.size()); }
        else { AMediaFormat_setInt32(f, "sample-rate", i32(t.rate)); AMediaFormat_setInt32(f, "channel-count", i32(t.channels)); AMediaFormat_setBuffer(f, "csd-0", t.config.data(), t.config.size()); }
        auto r = AMediaCodec_configure(c_, f, nullptr, nullptr, 0); AMediaFormat_delete(f); if (r != AMEDIA_OK || AMediaCodec_start(c_) != AMEDIA_OK) { AMediaCodec_delete(c_); throw Error("this device can't decode the film"); }
    }
    ~Device() override { AMediaCodec_stop(c_); AMediaCodec_delete(c_); }
    bool send(const Bytes& d, i64 at) override {
        ssize_t i = AMediaCodec_dequeueInputBuffer(c_, 2000); if (i < 0) return false;
        size_t room = 0; u8* to = AMediaCodec_getInputBuffer(c_, size_t(i), &room); if (!to || d.size() > room) throw Error("a piece of the film is too big for this device's decoder");
        std::memcpy(to, d.data(), d.size()); AMediaCodec_queueInputBuffer(c_, size_t(i), 0, d.size(), u64(std::max<i64>(at, 0)), d.empty() ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0); if (d.empty()) last_ = true; return true;
    }
    Got take(Picture* p, Sound* s, u32 wait) override {
        if (over_) return End;
        AMediaCodecBufferInfo b; ssize_t i = AMediaCodec_dequeueOutputBuffer(c_, &b, last_ ? 10000 : wait);
        if (i == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) { shape(); return take(p, s, wait); }
        if (i < 0) return Nothing;
        bool end = b.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM, any = b.size > 0; size_t room = 0; const u8* from = AMediaCodec_getOutputBuffer(c_, size_t(i), &room); std::string bad;
        if (any && from) {
            from += b.offset; const size_t have = size_t(b.size);
            if (t_.video) {
                const u32 w = t_.width, h = t_.height; p->at_us = b.presentationTimeUs; p->width = w; p->height = h; p->data.assign(size_t(w) * h * 3 / 2, 128); u8* o = p->data.data(); const bool planar = colours_ == 19 || colours_ == 20;
                if (planes_[0].across) { // it says where everything is
                    for (u32 k = 0; k < 3; k++) { const Plane& q = planes_[k]; const u32 pw = k ? w / 2 : w, ph = k ? h / 2 : h; if (q.at + u64(q.down) * (ph - 1) + u64(q.across) * (pw - 1) >= room) { bad = "this device's decoder gives smaller pictures than it says"; break; }
                        for (u32 y = 0; y < ph; y++) { const u8* in = from + q.at + size_t(q.down) * y; if (!k) { if (q.across == 1) std::memcpy(o + size_t(y) * w, in, w); else for (u32 x = 0; x < w; x++) o[size_t(y) * w + x] = in[x * q.across]; } else { u8* to = o + size_t(w) * h + size_t(y) * w + k - 1; for (u32 x = 0; x < pw; x++) to[x * 2] = in[x * q.across]; } } }
                } else {
                const size_t uv = size_t(row_) * rows_, last = planar ? uv + size_t(row_) / 2 * rows_ : uv + size_t(row_) * (h / 2 - 1) + w; if (!planar && colours_ != 21 && colours_ != 39 && colours_ != 0x7F420888) bad = fmt("this device gives films' colours in a way we don't know (%x)", colours_);
                else if (last > have + size_t(row_) * 16 || last > room) bad = "this device's decoder gives smaller pictures than it says";
                else {
                    for (u32 y = 0; y < h; y++, o += w) std::memcpy(o, from + size_t(y) * row_, w);
                    for (u32 y = 0; y < h / 2; y++, o += w) if (!planar) std::memcpy(o, from + uv + size_t(y) * row_, w); else { const u8 *u = from + uv + size_t(y) * (row_ / 2), *v = u + size_t(row_) / 2 * (rows_ / 2); for (u32 x = 0; x < w / 2; x++) { o[x * 2] = u[x]; o[x * 2 + 1] = v[x]; } }
                }
                }
            } else { s->at_us = b.presentationTimeUs; s->data.resize(have / 2); std::memcpy(s->data.data(), from, s->data.size() * 2); }
        }
        AMediaCodec_releaseOutputBuffer(c_, size_t(i), false); if (!bad.empty()) throw Error(bad);
        if (end) { over_ = true; if (!any) return End; }
        return any ? Something : Nothing;
    }
private:
    void shape() {
        AMediaFormat* f = AMediaCodec_getOutputFormat(c_); i32 v; auto get = [&](const char* n, u32 other) { return AMediaFormat_getInt32(f, n, &v) && v > 0 ? u32(v) : other; };
        colours_ = get("color-format", 21); row_ = get("stride", get("width", t_.width)); rows_ = get("slice-height", get("height", t_.height));
        // Where the three parts are, exactly: what kind, how many, width, height, two about bits, then for each its place, the steps across and down, and how much smaller it is
        void* image = nullptr; size_t n = 0; planes_[0].across = 0; if (t_.video && AMediaFormat_getBuffer(f, "image-data", &image, &n) && image && n >= 24 + 3 * 20) {
            u32 w[21]; std::memcpy(w, image, sizeof w); if (w[0] == 1 && w[1] >= 3 && w[4] == 8 && w[5] == 8 && w[9] == 1 && w[14] == 2 && w[15] == 2 && w[19] == 2 && w[20] == 2 && i32(w[7]) > 0 && i32(w[8]) > 0 && i32(w[12]) > 0 && i32(w[13]) > 0 && i32(w[17]) > 0 && i32(w[18]) > 0) for (u32 k = 0; k < 3; k++) planes_[k] = {w[6 + k * 5], w[7 + k * 5], w[8 + k * 5]}; }
        if (t_.video) logf(Log::Info, "film pictures: format %x, %u x %u%s", colours_, row_, rows_, planes_[0].across ? fmt(", parts at %u +%u, %u +%u, %u +%u", planes_[0].at, planes_[0].across, planes_[1].at, planes_[1].across, planes_[2].at, planes_[2].across).c_str() : "");
        AMediaFormat_delete(f);
    }
    Track t_; AMediaCodec* c_; bool last_ = false, over_ = false; struct Plane { u32 at = 0, across = 0, down = 0; } planes_[3]; u32 colours_ = 21, row_ = t_.width, rows_ = t_.height;
};
#endif
}
std::unique_ptr<Player> open(std::shared_ptr<Vfs::File> f) { return std::make_unique<Mp4>(std::move(f)); }
bool picture_size(const Bytes& sps, u32& w, u32& h) {
    Bytes b; for (size_t i = 5; i < sps.size(); i++) if (!(i > 6 && sps[i] == 3 && !sps[i - 1] && !sps[i - 2])) b.push_back(sps[i]); // after the mark and the kind, without the bytes that only keep marks from appearing by chance
    size_t at = 24; auto bit = [&] { const u32 v = at / 8 < b.size() ? b[at / 8] >> (7 - at % 8) & 1 : 0; at++; return v; }; auto bits = [&](u32 n) { u32 v = 0; while (n--) v = v << 1 | bit(); return v; };
    auto ue = [&] { u32 z = 0; while (z < 31 && at / 8 < b.size() && !bit()) z++; return (1u << z) - 1 + bits(z); }; auto se = [&] { const u32 v = ue(); return v & 1 ? i32(v / 2 + 1) : -i32(v / 2); };
    if (b.size() < 5) return false;
    const u32 profile = b[0]; u32 chroma = 1; ue();
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 || profile == 86 || profile == 118 || profile == 128) {
        chroma = ue(); if (chroma == 3) bit(); ue(); ue(); bit();
        if (bit()) for (u32 i = 0; i < (chroma == 3 ? 12u : 8u); i++) if (bit()) { i32 last = 8, next = 8; for (u32 j = 0; j < (i < 6 ? 16u : 64u); j++) { if (next) next = (last + se() + 256) % 256; last = next ? next : last; } }
    }
    ue(); const u32 order = ue(); if (!order) ue(); else if (order == 1) { bit(); se(); se(); u32 n = ue(); while (n-- && at / 8 < b.size()) se(); }
    ue(); bit(); w = (ue() + 1) * 16; const u32 rows = ue() + 1, whole = bit(); h = rows * 16 * (2 - whole); if (!whole) bit();
    bit(); if (bit()) { const u32 l = ue(), r = ue(), t = ue(), d = ue(), ux = chroma == 1 || chroma == 2 ? 2 : 1, uy = (chroma == 1 ? 2 : 1) * (2 - whole); if ((l + r) * ux >= w || (t + d) * uy >= h) return false; w -= (l + r) * ux; h -= (t + d) * uy; }
    return at / 8 <= b.size() && w >= 16 && h >= 16 && w <= 4096 && h <= 4096;
}
std::unique_ptr<Pieces> take_apart(std::shared_ptr<Vfs::File> f) { return std::make_unique<Mp4>(std::move(f)); }
std::unique_ptr<Decoder> make_decoder(const Track& t) {
#ifdef __ANDROID__
    return std::make_unique<Device>(t);
#else
    std::unique_ptr<Decoder> d = std::make_unique<Ffmpeg>(t); if (const char* ms = getenv("VITAMINK_LATE")) return std::make_unique<Late>(std::move(d), u32(atoi(ms)));
    return d;
#endif
}
// Feeds a decoder and empties it on a thread of its own.
class Apart final : public Decoder {
public:
    explicit Apart(std::unique_ptr<Decoder> d) : d_(std::move(d)), thread_([this] { run(); }) {}
    ~Apart() override { { std::lock_guard g(lock_); quit_ = true; } more_.notify_all(); thread_.join(); }
    bool send(const Bytes& b, i64 at) override { std::lock_guard g(lock_); check(); if (in_.size() >= 32) return false; in_.push_back({b, at}); more_.notify_all(); return true; }
    Got take(Picture* p, Sound* s, u32 wait) override {
        std::unique_lock g(lock_); if (out_.empty() && wait) got_.wait_for(g, std::chrono::microseconds(wait), [&] { return !out_.empty() || !why_.empty(); });
        if (out_.empty()) { check(); return Nothing; }
        if (out_.front().got == End) return End;
        Item i = std::move(out_.front()); out_.pop_front(); more_.notify_all(); if (p) *p = std::move(i.p); if (s) *s = std::move(i.s); return i.got;
    }
private:
    struct Item { Got got; Picture p; Sound s; };
    void check() { if (!why_.empty()) throw Error(why_); }
    void run() {
        std::unique_lock g(lock_); bool busy = false; // busy: something's been put in that may still come out
        try {
            while (!quit_) {
                if (in_.empty() || out_.size() >= 16) { if (busy && out_.size() < 16) more_.wait_for(g, std::chrono::milliseconds(1)); else more_.wait(g, [&] { return quit_ || (!in_.empty() && out_.size() < 16) || (busy && out_.size() < 16); }); }
                if (quit_) return;
                if (!in_.empty()) { auto b = std::move(in_.front()); in_.pop_front(); g.unlock(); const bool ok = d_->send(b.first, b.second); g.lock(); if (ok) busy = true; else { in_.push_front(std::move(b)); if (out_.empty()) more_.wait_for(g, std::chrono::milliseconds(1)); } }
                while (out_.size() < 16 && !quit_) { Item i{}; g.unlock(); i.got = d_->take(&i.p, &i.s, 0); g.lock(); if (i.got == Nothing) break; const bool end = i.got == End; out_.push_back(std::move(i)); got_.notify_all(); if (end) return; }
            }
        } catch (const std::exception& e) { if (!g.owns_lock()) g.lock(); why_ = e.what(); if (why_.empty()) why_ = "it couldn't be decoded"; got_.notify_all(); }
    }
    std::unique_ptr<Decoder> d_; std::mutex lock_; std::condition_variable more_, got_; std::deque<std::pair<Bytes, i64>> in_; std::deque<Item> out_; std::string why_; bool quit_ = false; std::thread thread_;
};
std::unique_ptr<Decoder> make_decoder_apart(const Track& t) {
#ifndef __ANDROID__
    if (!getenv("VITAMINK_LATE")) return make_decoder(t); // (FFmpeg answers straight away)
#endif
    return std::make_unique<Apart>(make_decoder(t));
}
}
