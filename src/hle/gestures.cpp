// SPDX-License-Identifier: GPL-3.0-or-later
// SceSystemGesture: makes taps, drags, holds, pinches and turns out of where fingers are.
// There's no public description of it. How the events are laid out was read from how a game uses them; how far and how long count is our judgement.
#include "hle.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <vector>
#define K e.kernel

namespace {
enum : u32 { BAD = 0x80890001, NONE = 0x80890005 };      // (programs only look at whether it's negative)
enum State : u32 { Begin = 1, Active = 2, End = 3 };
enum Kind : u32 { Tap = 1, Drag = 2, Hold = 4, Pinch = 8, Turn = 16 };
constexpr float MOVED = 32;                              // in the panel's units: 16 pixels
constexpr u64 TAP_US = 400000, AGAIN_US = 350000;
struct Point { i16 x = 0, y = 0; };
float apart(Point a, Point b) { return std::hypot(float(a.x) - b.x, float(a.y) - b.y); }
float turn(Point a, Point b) { return std::atan2(float(b.y) - a.y, float(b.x) - a.x); }
struct Finger { u16 id; u8 report; u32 state; Point first, now, by; u64 since; bool moved = false; };
struct Event { u32 id, state; u16 finger[2]{}; Point at[2], by[2], first[2]; float amount = 0; u32 count = 0; u64 time = 0; };
struct Recognizer {
    u32 kind, port; i16 area[4]; u32 taps = 1; u64 hold_us = 500000; std::vector<Event> events;
    Point last{}; u64 last_time = 0; u32 count = 0; float from = 0, before = 0; u16 pair[2]{}; std::vector<u16> done;  // done: fingers that have had their event
    bool holds(Point p) const { return p.x >= area[0] && p.y >= area[1] && p.x < area[0] + area[2] && p.y < area[1] + area[3]; }
};
struct Gestures { bool on = false; std::vector<Finger> fingers[2]; std::map<u32, Recognizer> all; u16 next_finger = 1; u32 next_event = 1; u64 time = 0, step = 0; };
Gestures& G(Env& e) { if (!e.gestures) e.gestures = std::make_shared<Gestures>(); return *static_cast<Gestures*>(e.gestures.get()); }

void fingers(Env& e, Gestures& g, u32 port, u32 data) {
    auto& v = g.fingers[port]; std::erase_if(v, [](auto& f) { return f.state == End; }); std::vector<bool> seen(v.size());
    if (data) {
        const u64 was = g.time; g.time = e.mem.read<u64>(data); if (g.time != was) g.step = was ? g.time - was : 0;
        for (u32 i = 0, n = std::min(e.mem.read<u32>(data + 12), 8u); i < n; i++) {
            const u32 q = data + 16 + i * 16; const u8 id = e.mem.read<u8>(q); const Point p{e.mem.read<i16>(q + 2), e.mem.read<i16>(q + 4)};
            auto it = std::find_if(v.begin(), v.end(), [&](auto& f) { return f.report == id; });
            if (it == v.end()) { Finger f{g.next_finger, id, Begin, p, p, {}, g.time}; if (!++g.next_finger) g.next_finger = 1; v.push_back(f); seen.push_back(true); continue; }
            seen[size_t(it - v.begin())] = true; it->state = Active; it->by = {i16(p.x - it->now.x), i16(p.y - it->now.y)}; it->now = p; it->moved |= apart(it->first, p) > MOVED;
        }
    }
    for (size_t i = 0; i < v.size(); i++) if (!seen[i]) { v[i].state = End; v[i].by = {}; }
}

void look(Gestures& g, Recognizer& r) {
    auto& v = g.fingers[r.port]; auto finger = [&](u16 id) -> Finger* { for (auto& f : v) if (f.id == id) return &f; return nullptr; };
    auto had = [&](u16 id) { return std::find(r.done.begin(), r.done.end(), id) != r.done.end(); };
    std::erase_if(r.done, [&](u16 id) { return !finger(id); }); std::erase_if(r.events, [](auto& x) { return x.state == End; });
    auto place = [&](Event& x, u32 i, const Finger& f) { x.finger[i] = f.id; x.at[i] = f.now; x.by[i] = f.by; x.first[i] = f.first; x.time = g.time; };
    if (r.kind == Tap) {
        for (auto& f : v) if (f.state == End && !f.moved && !had(f.id) && g.time - f.since <= TAP_US && r.holds(f.first)) {
            const bool again = r.count && r.count < r.taps && f.since - r.last_time <= AGAIN_US && apart(f.now, r.last) <= MOVED * 3;
            r.count = again ? r.count + 1 : 1; r.last = f.now; r.last_time = g.time; r.done.push_back(f.id);
            Event x{g.next_event++, End}; place(x, 0, f); x.count = r.count; r.events.push_back(x);
        }
        return;
    }
    if (r.kind == Drag || r.kind == Hold) {
        for (auto& x : r.events) { Finger* f = finger(x.finger[0]); if (!f) { x.state = End; continue; } x.state = f->state == End ? End : Active; place(x, 0, *f); }
        for (auto& f : v) if (f.state != End && !had(f.id) && r.holds(f.first) && (r.kind == Drag ? f.moved : !f.moved && g.time - f.since >= r.hold_us)) {
            r.done.push_back(f.id); Event x{g.next_event++, Begin}; place(x, 0, f); r.events.push_back(x);
        }
        return;
    }
    // Two fingers: how much further apart they are than they were at first, or how far they've turned
    Finger *a = finger(r.pair[0]), *b = finger(r.pair[1]); const bool over = !a || !b || a->state == End || b->state == End;
    if (over && r.pair[0]) { for (auto& x : r.events) { x.state = End; x.by[0] = x.by[1] = {}; x.time = g.time; } r.pair[0] = r.pair[1] = 0; return; }
    if (!r.pair[0]) {
        Finger* two[2]{}; u32 n = 0; for (auto& f : v) if (n < 2 && f.state != End && r.holds(f.first)) two[n++] = &f;
        if (n < 2) return;
        for (u32 i = 0; i < 2; i++) r.pair[i] = two[i]->id;
        r.from = r.kind == Pinch ? std::max(apart(two[0]->now, two[1]->now), 1.f) : 0; r.before = turn(two[0]->now, two[1]->now); return;
    }
    float amount, far;
    if (r.kind == Pinch) { const float d = apart(a->now, b->now); amount = d / r.from; far = std::fabs(d - r.from); }
    else { const float t = turn(a->now, b->now); r.from += std::remainder(t - r.before, 2 * float(M_PI)); r.before = t; amount = r.from; far = std::fabs(amount) * apart(a->now, b->now) / 2; }
    if (r.events.empty()) { if (far <= MOVED) return; r.events.push_back({g.next_event++, Begin}); } else r.events[0].state = Active;
    Event& x = r.events[0]; place(x, 0, *a); place(x, 1, *b); x.amount = amount;
}

u32 give(Env& e, const Recognizer& r, const Event& x, u32 out) {
    if (!out) return BAD;
    std::memset(e.mem.host(out, 56), 0, 56); auto put = [&](u32 at, Point p) { e.mem.write<i16>(out + at, p.x); e.mem.write<i16>(out + at + 2, p.y); };
    e.mem.write<u32>(out, x.id); e.mem.write<u32>(out + 4, x.state); e.mem.write<u32>(out + 8, r.kind); e.mem.write<u64>(out + 16, x.time);
    if (r.kind >= Pinch) { e.mem.write<float>(out + 24, x.amount); for (u32 i = 0; i < 2; i++) { const u32 q = 28 + i * 14; e.mem.write<u16>(out + q, x.finger[i]); put(q + 2, x.at[i]); put(q + 6, x.by[i]); put(q + 10, x.first[i]); } return 0; }
    e.mem.write<u16>(out + 24, x.finger[0]);
    if (r.kind == Tap) { put(26, x.at[0]); e.mem.write<u8>(out + 30, u8(x.count)); }
    else if (r.kind == Hold) put(26, x.first[0]);
    else { put(26, x.by[0]); put(30, x.at[0]); put(34, x.first[0]); }
    return 0;
}
Recognizer* find(Env& e, u32 at) { auto& m = G(e).all; auto it = m.find(at); return it == m.end() ? nullptr : &it->second; }
bool area(Env& e, Recognizer& r, u32 rect) { const i16 whole[4] = {0, 0, 1920, 1088}; for (u32 i = 0; i < 4; i++) r.area[i] = rect ? e.mem.read<i16>(rect + i * 2) : whole[i]; return r.area[2] > 0 && r.area[3] > 0; }
}

void register_gestures(Hle& h) {
    const char* S = "SceSystemGesture";
    h.add(S, "sceSystemGestureInitializePrimitiveTouchRecognizer", +[](Env& e, u32) -> u32 { G(e) = {}; G(e).on = true; return 0; });
    h.add(S, "sceSystemGestureFinalizePrimitiveTouchRecognizer", +[](Env& e) -> u32 { G(e) = {}; return 0; });
    h.add(S, "sceSystemGestureResetPrimitiveTouchRecognizer", +[](Env& e) -> u32 { for (auto& v : G(e).fingers) v.clear(); return 0; });
    h.add(S, "sceSystemGestureUpdatePrimitiveTouchRecognizer", +[](Env& e, u32 front, u32 back) -> u32 { auto& g = G(e); if (!g.on) return BAD; fingers(e, g, 0, front); fingers(e, g, 1, back); return 0; });
    h.add(S, "sceSystemGestureGetPrimitiveTouchEventsCount", +[](Env& e) -> u32 { auto& g = G(e); return u32(g.fingers[0].size() + g.fingers[1].size()); });
    // The same fingers, listed: 96 bytes for each
    h.add(S, "sceSystemGestureGetPrimitiveTouchEvents", +[](Env& e, u32 out, u32 room, Ptr<u32> count) -> u32 {
        auto& g = G(e); if (!g.on || !out) return BAD;
        u32 n = 0; for (auto& v : g.fingers) for (auto& f : v) {
            if (n == room) break;
            const u32 q = out + n++ * 96; std::memset(e.mem.host(q, 96), 0, 96); auto put = [&](u32 at, Point p) { e.mem.write<i16>(q + at, p.x); e.mem.write<i16>(q + at + 2, p.y); };
            e.mem.write<u32>(q, f.state); e.mem.write<u16>(q + 4, f.id); put(6, f.first); put(12, f.now); put(18, f.by); e.mem.write<u64>(q + 24, g.step); e.mem.write<u64>(q + 32, g.time - f.since);
        }
        if (count) count.write(e, n); return 0; });
    h.add(S, "sceSystemGestureCreateTouchRecognizer", +[](Env& e, u32 at, u32 kind, u32 port, u32 rect, u32 how) -> u32 {
        kind &= 255; port &= 255; if (!at || port > 1 || !kind || kind > Turn || kind & (kind - 1)) return BAD;
        Recognizer r{}; r.kind = kind; r.port = port; r.taps = 1; r.hold_us = 500000; if (!area(e, r, rect)) return BAD;
        if (how && kind == Tap) r.taps = std::max<u32>(e.mem.read<u8>(how), 1);
        if (how && kind == Hold) r.hold_us = std::min<u64>(e.mem.read<u64>(how), 60000) * 1000;
        G(e).all[at] = r; return 0; });
    h.add(S, "sceSystemGestureResetTouchRecognizer", +[](Env& e, u32 at) -> u32 { Recognizer* r = find(e, at); if (!r) return BAD; r->events.clear(); r->count = 0; r->pair[0] = r->pair[1] = 0; r->done.clear(); return 0; });
    h.add(S, "sceSystemGestureUpdateTouchRecognizer", +[](Env& e, u32 at) -> u32 { Recognizer* r = find(e, at); if (!r) return BAD; look(G(e), *r); return 0; });
    h.add(S, "sceSystemGestureUpdateTouchRecognizerRectangle", +[](Env& e, u32 at, u32 rect) -> u32 { Recognizer* r = find(e, at); return r && rect && area(e, *r, rect) ? 0 : BAD; });
    h.add(S, "sceSystemGestureGetTouchEventsCount", +[](Env& e, u32 at) -> u32 { Recognizer* r = find(e, at); return r ? u32(r->events.size()) : BAD; });
    h.add(S, "sceSystemGestureGetTouchEvents", +[](Env& e, u32 at, u32 out, u32 room, Ptr<u32> count) -> u32 { // 144 bytes for each
        Recognizer* r = find(e, at); if (!r || !out) return BAD;
        u32 n = 0; for (auto& x : r->events) { if (n == room) break; give(e, *r, x, out + n++ * 144); }
        if (count) count.write(e, n); return 0; });
    h.add(S, "sceSystemGestureGetTouchEventByIndex", +[](Env& e, u32 at, u32 n, u32 out) -> u32 { Recognizer* r = find(e, at); if (!r) return BAD; return n < r->events.size() ? give(e, *r, r->events[n], out) : NONE; });
    h.add(S, "sceSystemGestureGetTouchEventByEventID", +[](Env& e, u32 at, u32 id, u32 out) -> u32 { Recognizer* r = find(e, at); if (!r) return BAD; for (auto& x : r->events) if (x.id == id) return give(e, *r, x, out); return NONE; });
}
