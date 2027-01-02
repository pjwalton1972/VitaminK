// SPDX-License-Identifier: GPL-3.0-or-later
// SceGxm, the graphics library. Its objects are only handles as far as programs
// know, so ours are small and live on our side; the few structures that programs
// keep themselves (textures, surfaces) are laid out so that copies of them work.
#include "hle.h"
#include "../gxm/renderer.h"
#include <algorithm>
#include <cmath>
#include <deque>
#include <set>
#define K e.kernel

enum : u32 { NOT_INITIALISED = 0x805B0000, INITIALISED = 0x805B0001, NO_ROOM = 0x805B0002, BAD_VALUE = 0x805B0003, BAD_POINTER = 0x805B0004, NOT_IN_SCENE = 0x805B0006, IN_SCENE = 0x805B0007, NO_PROGRAM = 0x805B0008, IN_USE = 0x805B000C, NOT_RESERVED = 0x805B0011, BAD_TEXTURE = 0x805B0018 };
constexpr u32 SVC_NEXT_FLIP = Hle::INTERNAL + 1;

static constexpr u32 BLOCKS = 14;
struct Context {
    bool masked = false; // some of the scene's been covered over (see mask_fp)
    gxm::State state; u32 vp = 0, fp = 0, streams[16]{}, vertex_uniforms = 0, fragment_uniforms = 0, vertex_blocks[BLOCKS]{}, fragment_blocks[BLOCKS]{}; gxm::Texture textures[16], vertex_textures[16]; bool in_scene = false; u32 wider = 1, taller = 1; bool halved = false; // how many samples there are each way, where a picture keeps them all
    u32 draw_vp = 0; // for precomputed draws
    // Everything that a precomputed state says is used instead of the context's own, which is still there when it's taken away again
    struct Prepared { u32 program = 0, uniforms = 0, blocks[BLOCKS]{}; gxm::Texture textures[16]; } prepared[2]; // vertices' and pixels'
    // Those that only record: a list at a time, with the numbers for programs in memory that the program gives (vertices' and pixels')
    bool records = false, recording = false; u32 commands = 0; struct Room { u32 at = 0, size = 0, used = 0; } room[2]; std::shared_ptr<std::vector<struct Recorded>> list;
    struct { u32 buffer = 0, stride = 0, index = 0; bool on = false, only_set = false; std::map<u32, bool> asked; } seen; // whether each thing drawn could be seen, or how much of it
};
struct Recorded { Context x; u32 prim, format, indices, count, instances; };
struct CommandList { u32 context, commands; std::shared_ptr<std::vector<Recorded>> draws; };
struct Flip { u32 old_sync, data; u64 drawn; }; // drawn: once the renderer's got this far
struct Gxm {
    u32 max_pending = 1, data_size = 0, callback = 0; std::deque<Flip> flips; bool flipping = false; u32 flip_old = 0, thread = 0, uid = 0, data_slots = 0, slot = 0, code = 0;
    std::map<u32, int> busy;                    // sync objects of buffers that are still on the screen
    std::map<u32, Context> contexts; std::map<u32, gxm::VertexProgram> vps; std::map<u32, gxm::FragmentProgram> fps; std::map<u32, u32> programs; // patcher id -> program
    struct Target { u32 width, height, samples, block = 0; }; std::map<u32, Target> targets; std::map<u64, std::shared_ptr<gxp::Program>> parsed; std::map<u32, u32> user_data;
    std::unique_ptr<gxm::Renderer> renderer; bool tried = false; u32 notifications = 0;
    std::map<u32, CommandList> lists; u32 next_list = 1;
    u32 ring = 0, ring_at = 0; static constexpr u32 RING = 0x400000;
    u32 handles = 0, next = 0; std::vector<u32> spare; // guest addresses that stand for our objects
    u32 handle(Env& e) {
        if (!spare.empty()) { u32 h = spare.back(); spare.pop_back(); return h; }
        if (!handles || next == 0x10000) { handles = e.mem.allocate(0x10000, "graphics handles", Memory::PHYCONT); next = 0; if (!handles) throw Error("out of memory for graphics objects"); }
        next += 64; return handles + next - 64;
    }
    u32 reserve(Context& x, u32 which, u32 bytes) {
        if (auto& m = x.room[which]; x.records && m.at) { const u32 at = (m.used + 15) & ~15u; if (at + bytes <= m.size) { m.used = at + bytes; return m.at + at; } }
        return reserve(bytes);
    }
    u32 reserve(u32 bytes) { bytes = (bytes + 63) & ~63u; if (bytes > RING) return 0; if (ring_at + bytes > RING) ring_at = 0; ring_at += bytes; return ring + ring_at - bytes; }
};
static Gxm& lib(Env& e) { if (!e.gxm) throw Error("the graphics library is used before it's started"); return *e.gxm; }
#define G lib(e)
static Context& ctx(Env& e, u32 c) { auto it = G.contexts.find(c); if (it == G.contexts.end()) throw Error("a drawing context that doesn't exist"); return it->second; }
static gxm::State& st(Env& e, u32 c) { return ctx(e, c).state; }

// ---- Starting, and the display queue: a guest thread that calls the program's own function for each new frame
static u32 initialise(Env& e, Ptr<u32> p) {
    if (e.gxm) return INITIALISED;
    if (!p) return BAD_POINTER;
    e.gxm = std::make_shared<Gxm>(); Gxm& g = G;
    g.max_pending = std::max(1u, p.read(e, 1)); g.callback = p.read(e, 2); g.data_size = p.read(e, 3);
    g.ring = e.mem.allocate(Gxm::RING, "shader uniforms", Memory::PHYCONT); g.notifications = e.mem.allocate(0x1000, "graphics notifications", Memory::PHYCONT);
    g.code = e.mem.allocate(0x10000, "display queue", Memory::PHYCONT); g.data_slots = g.code + 0x1000; g.uid = K.new_uid();
    if (!g.ring || !g.notifications || !g.code) return NO_ROOM;
    //  ldr r4, callback;  loop: svc next (r0 = its data);  blx r4;  b loop
    const u32 code[] = {0xE59F4008, 0xEF000000 | SVC_NEXT_FLIP, 0xE12FFF34, 0xEAFFFFFC, g.callback};
    for (u32 i = 0; i < 5; i++) e.mem.write<u32>(g.code + i * 4, code[i]);
    e.cpu.invalidate(g.code, 20);
    u32 error = 0; Thread* t = K.create_thread("SceGxmDisplayQueue", g.code, 64, 0x4000, 0, 0, error); if (!t) return error;
    g.thread = t->uid; K.start_thread(*t, 0, 0); return 0;
}
static void next_flip(Env& e) {
    Gxm& g = G;
    if (g.flipping) { g.flipping = false; if (int& n = g.busy[g.flip_old]; n > 0) n--; K.wake(g.uid); } // the last one is on the screen now
    gxm::Renderer* d = g.renderer.get();
    auto take = [&g, d](u32& r) { if (g.flips.empty() || (d && d->finished() < g.flips.front().drawn)) return false; Flip f = g.flips.front(); g.flips.pop_front(); g.flipping = true; g.flip_old = f.old_sync; r = f.data; return true; };
    u32 r = 0; if (take(r)) { e.cpu.regs()[0] = r; return; }
    if (d && d->asked()) K.poll_every(250, take); else K.wait(g.uid, take); // (the drawing thread can't wake us)
}
static u32 add_flip(Env& e, u32 old_sync, u32 new_sync, u32 data) {
    (void)new_sync; Gxm& g = G; if (g.data_size > 0x400) return BAD_VALUE;
    auto add = [&g, old_sync](u32 slot) { g.busy[old_sync]++; g.flips.push_back({old_sync, slot, g.renderer ? g.renderer->asked() : 0}); };
    u32 slots = std::min(32u, g.max_pending + 2), slot = g.data_slots + g.slot * 0x400; g.slot = (g.slot + 1) % slots;
    std::memcpy(e.mem.host(slot, g.data_size + 1), e.mem.host(data, g.data_size), g.data_size);
    auto room = [&g] { return g.flips.size() + g.flipping < g.max_pending; };
    if (room()) { add(slot); K.wake(g.uid); return 0; }
    K.wait(g.uid, [room, add, slot](u32& r) { if (!room()) return false; add(slot); r = 0; return true; }); // (only the queue's own thread makes room, and it looks again straight after)
    return 0;
}
static u32 finish_flips(Env& e) {
    if (!e.gxm) return NOT_INITIALISED;
    Gxm& g = G; auto idle = [&g](u32&) { return g.flips.empty() && !g.flipping; };
    u32 r; if (!idle(r)) K.wait(g.uid, idle);
    return 0;
}
static u32 terminate(Env& e) {
    if (!e.gxm) return NOT_INITIALISED;
    if (G.renderer) G.renderer->settle();
    if (Thread* t = K.thread(G.thread); t && G.thread) { t->state = TState::Dormant; K.delete_thread(G.thread); }
    for (u32 b : {G.ring, G.notifications, G.code}) e.mem.release(b);
    e.on_show = {}; e.showing = {}; e.shown = {}; e.report = {}; e.gxm.reset(); return 0;
}

// ---- Shader programs. Their parameters are read straight out of the program's own copy.
static std::shared_ptr<gxp::Program> parsed(Env& e, u32 header) {
    u32 size = e.mem.read<u32>(header + 8); if (size < 0x98 || size > 0x400000) throw Error("a damaged shader");
    const u8* d = e.mem.host(header, size); auto& p = G.parsed[gxm::hash(d, size)];
    if (!p) p = std::make_shared<gxp::Program>(gxp::parse(d, size));
    return p;
}
static u32 param_at(Env& e, u32 prog, u32 i) { return prog + 0x28 + e.mem.read<u32>(prog + 0x28) + i * 16; }
static u32 param_flags(Env& e, u32 p) { return e.mem.read<u16>(p + 4); }
static u32 param_name(Env& e, u32 p) { return p + e.mem.read<u32>(p); }
static u32 find_param(Env& e, u32 prog, Str name) {
    std::string n = name.get(e); u32 c = e.mem.read<u32>(prog + 0x24);
    for (u32 i = 0; i < c; i++) if (u32 p = param_at(e, prog, i); e.mem.cstr(param_name(e, p)) == n) return p;
    return 0;
}
static u16 to_half(float f) {
    u32 b; std::memcpy(&b, &f, 4); u32 s = b >> 16 & 0x8000; int x = int(b >> 23 & 255) - 112; u32 m = b & 0x7FFFFF;
    if (x >= 31) return u16(s | 0x7C00 | ((b >> 23 & 255) == 255 && m ? 0x200 : 0));
    if (x <= 0) { if (x < -10) return u16(s); m |= 0x800000; u32 sh = u32(14 - x); return u16(s | ((m + (1u << (sh - 1))) >> sh)); }
    return u16(s + (u32(x) << 10) + ((m + 0x1000) >> 13));
}
static u32 set_uniform(Env& e, u32 buffer, u32 param, u32 offset, u32 count, Ptr<float> src) {
    if (!buffer || !param) return BAD_POINTER;
    u32 fl = param_flags(e, param), type = fl >> 4 & 15, comps = std::max(1u, fl >> 8 & 15), base = buffer + e.mem.read<u32>(param + 12) * 4;
    u32 step = comps == 3 ? 4 : comps;           // three-part values in arrays leave the fourth place empty
    for (u32 i = 0; i < count; i++) {
        u32 n = offset + i, at = n / comps * step + n % comps; float v = src.read(e, i);
        switch (type) {
        case 0: e.mem.write<float>(base + at * 4, v); break;
        case 1: e.mem.write<u16>(base + at * 2, to_half(v)); break;
        case 3: e.mem.write<u32>(base + at * 4, u32(v)); break; case 4: e.mem.write<i32>(base + at * 4, i32(v)); break;
        case 5: case 6: e.mem.write<i16>(base + at * 2, i16(i32(v))); break;
        default: return BAD_VALUE;
        }
    }
    return 0;
}
static u32 create_vp(Env& e, u32, u32 id, u32 attrs, u32 n_attrs, u32 streams, u32 n_streams, Ptr<u32> out) {
    auto it = G.programs.find(id); if (it == G.programs.end() || n_attrs > 16 || n_streams > 16) return BAD_VALUE;
    gxm::VertexProgram v; v.header = it->second; v.code = parsed(e, v.header);
    if (v.code->fragment) return BAD_VALUE;
    for (u32 i = 0; i < n_attrs; i++) { u32 a = attrs + i * 8; v.attributes.push_back({e.mem.read<u16>(a), e.mem.read<u16>(a + 2), e.mem.read<u8>(a + 4), e.mem.read<u8>(a + 5), e.mem.read<u16>(a + 6)}); }
    for (u32 i = 0; i < n_streams; i++) v.streams.push_back({e.mem.read<u16>(streams + i * 4), e.mem.read<u16>(streams + i * 4 + 2)});
    Bytes k; auto add = [&k](const void* p, size_t n) { auto b = static_cast<const u8*>(p); k.insert(k.end(), b, b + n); };
    u64 h = gxm::hash(e.mem.host(v.header, v.code->size), v.code->size); add(&h, 8); add(v.attributes.data(), v.attributes.size() * 8); add(v.streams.data(), v.streams.size() * 4); k.push_back('v');
    v.id = gxm::hash(k.data(), k.size()); u32 handle = G.handle(e); G.vps[handle] = v; out.write(e, handle); return 0;
}
static u32 create_fp(Env& e, u32, u32 id, u32, u32 /*smoothing: the scene decides*/, u32 blend, u32, Ptr<u32> out) {
    auto it = G.programs.find(id); if (it == G.programs.end()) return BAD_VALUE;
    gxm::FragmentProgram f; f.header = it->second; f.code = parsed(e, f.header); if (!f.code->fragment) return BAD_VALUE;
    f.id = gxm::hash(e.mem.host(f.header, f.code->size), f.code->size) ^ 0x66;
    if (blend) { const u8* b = e.mem.host(blend, 4); f.blend = true; f.mask = b[0]; f.color_func = b[1] & 15; f.alpha_func = b[1] >> 4; f.color_src = b[2] & 15; f.color_dst = b[2] >> 4; f.alpha_src = b[3] & 15; f.alpha_dst = b[3] >> 4;
        if ((f.color_func >= 4 && !f.color_src && !f.color_dst) || (f.alpha_func >= 4 && !f.alpha_src && !f.alpha_dst)) return BAD_VALUE; } // (the smaller or larger, of nothing and nothing)
    if (const auto& own = f.code->blend; own.on) { f.blend = true; f.color_func = own.func; f.color_src = own.src; f.color_dst = own.dst; f.alpha_func = 1; f.alpha_src = own.alpha_src; f.alpha_dst = 0; }
    u32 handle = G.handle(e); G.fps[handle] = f; out.write(e, handle); return 0;
}
// A program that colours nothing: where a shape that's drawn with it passes its tests, what comes after can be drawn on, and where it fails them it can't.
// That's until the scene ends, and everywhere can be at first. The Vita has a bit for each dot for this. We use the top one of the stencil, the other way up.
static u32 mask_fp(Env& e, u32, Ptr<u32> out) {
    static const auto nothing = [] { auto p = std::make_shared<gxp::Program>(); p->fragment = true; p->size = p->flags = 0; p->pa_count = p->sa_count = p->default_uniforms = p->varyings_out = p->coords_out = 0; p->result.components = 0; return p; }();
    gxm::FragmentProgram f; f.code = nothing; f.id = 0x3A5C; f.mask = 0; f.sets_mask = true; const u32 h = G.handle(e); G.fps[h] = f; out.write(e, h); return 0;
}
static void cover(gxm::State& s, bool sets) {
    constexpr u32 ZERO = 1, REPLACE = 2, COVER = 0x80; if (!s.two_sided) s.stencil[1] = s.stencil[0];
    // How far away things are has no say in it: Unity marks out the screen with the last frame's distances still there, and the usual test for them on.
    if (sets) { s.depth_func = 7u << 22; s.depth_write = false; }
    for (auto& x : s.stencil) {
        const u32 how = x.func >> 25 & 7, pass = x.pass & ~7u, fail = x.fail & ~7u, deep = x.depth_fail & ~7u; // 0 never, 1 less, 2 the same, 3 less or the same, 4 more, 5 not the same, 6 more or the same, 7 always
        if (sets) { x.compare &= ~COVER; x.ref |= COVER; x.write = COVER; x.pass = pass | ZERO; x.fail = fail | REPLACE; x.depth_fail = deep | REPLACE; continue; }
        x.ref &= ~COVER; x.write &= ~COVER;
        if (how == 7) { x.func = (x.func & ~(7u << 25)) | 2u << 25; x.compare = COVER; x.fail = fail; } // otherwise always: now where it isn't covered
        else if (how == 2 || how == 4 || how == 6) x.compare |= COVER;                                  // (for the other three, a covered dot would pass. They aren't handled.)
    }
}
template <class M> static u32 release(Env& e, M& m, u32 h) { auto it = m.find(h); if (it == m.end()) return BAD_VALUE; if (!--it->second.refs) { if (G.renderer) G.renderer->settle(); // (it may still be wanted)
        m.erase(it); G.spare.push_back(h); } return 0; }

// ---- Surfaces. Ours are: 0 gamma, 1 format, 2 type, 3 width | height << 16, 4 stride, 5 address, 6 clip's start, 7 clip's end, then a texture of the same memory
static u32 color_init(Env& e, Ptr<u32> s, u32 format, u32 type, u32 scale, u32 out_size, u32 w, u32 h, u32 stride, u32 data) {
    if (!s) return BAD_POINTER;
    if (!w || !h || w > 4096 || h > 4096 || !data) return BAD_VALUE;
    (void)out_size; const u32 v[12] = {scale, format, type | 1, w | h << 16, stride, data, 0, (w - 1) | (h - 1) << 16};
    for (u32 i = 0; i < 12; i++) s.write(e, v[i], i);
    return 0;
}
static bool surface(Env& e, Ptr<u32> s, gxm::Surface& o) {
    if (!s || !(s.read(e, 2) & 1)) return false;
    u32 wh = s.read(e, 3); o = {s.read(e, 5), s.read(e, 1), s.read(e, 2) & ~1u, wh & 0xFFFF, wh >> 16, s.read(e, 4), (s.read(e) & 0x3000) != 0}; return true;
}
static gxm::Renderer* renderer(Env& e) {
    if (!G.tried) {
        G.tried = true;
        try {
            std::string keep; if (!e.vfs.data.empty() && !e.vfs.title_id.empty()) { std::error_code ec; auto dir = e.vfs.data / "cache"; std::filesystem::create_directories(dir, ec); keep = (dir / (e.vfs.title_id + ".pipelines")).string(); }
            G.renderer = gxm::make_renderer(e.mem, [&e](const std::string& s) { e.problem("Something couldn't be drawn: " + s + "."); }, keep, K.real_time || getenv("VITAMINK_APART")); logf(Log::Info, "drawing with %s", G.renderer->device().c_str());
            gxm::Renderer* r = G.renderer.get(); e.on_show = [r](u32 b, u32 w, u32 h, u32 p) { r->show(b, w, h, p); }; e.showing = [r] { return r->showing(); }; e.report = [r] { return r->report(); }; e.shown = [r](std::vector<u32>& px, u32& w, u32& h) { return r->shown(px, w, h); };
        }
        catch (const std::exception& x) { e.problem(std::string("Nothing can be drawn: ") + x.what() + "."); }
    }
    return G.renderer.get();
}
static void default_view(gxm::State& s, u32 w, u32 h) {
    const float v[6] = {float(w) / 2, float(w) / 2, float(h) / 2, -float(h) / 2, 0.5f, 0.5f}; std::memcpy(s.viewport, v, 24);
    s.clip_mode = 0x80000000; s.clip[0] = s.clip[1] = 0; s.clip[2] = w - 1; s.clip[3] = h - 1;
}
// For finding out what's wrong with a picture: VITAMINK_FRAME=SECONDS:SCENES:FOLDER saves what comes out of that many scenes, and lists what's drawn in them.
// VITAMINK_STEP=SCENE as well: saves each thing that's drawn in that one of them by itself.
struct Probe { double from = -1; int left = 0, n = 0; std::string to; gxm::Scene scene, begun; FILE* log = nullptr; int step = -1, steps = 0; } probe;
static bool probing(Env& e) {
    if (static bool asked = false; !asked) { asked = true; if (const char* s = getenv("VITAMINK_FRAME")) { char to[512]; if (sscanf(s, "%lf:%d:%511s", &probe.from, &probe.left, to) == 3) { probe.to = to; probe.log = fopen((probe.to + "/draws.txt").c_str(), "w"); } if (const char* k = getenv("VITAMINK_STEP")) probe.step = atoi(k); } }
    if (!e.probe_next.empty()) { char to[512]; int step = -1; if (sscanf(e.probe_next.c_str(), "%d:%d:%511s", &probe.left, &step, to) == 3) { if (probe.log) fclose(probe.log); probe.to = to; probe.from = 0; probe.n = probe.steps = 0; probe.step = step; probe.log = fopen((probe.to + "/draws.txt").c_str(), "w"); } e.probe_next.clear(); }
    return probe.log && probe.left > 0 && double(K.now()) / 1e6 >= probe.from;
}
static u32 name_of(Env& e, u32 prog) { if (!prog) return 0; u32 n = e.mem.read<u32>(prog + 8), sum = 2166136261u; const u8* p = e.mem.host(prog, n); for (u32 k = 0; k < n; k++) sum = (sum ^ p[k]) * 16777619u; return sum; }
static void probe_draw(Env& e, const gxm::Draw& d) {
    const gxm::State& s = *d.state; const auto& f = *d.fp; FILE* o = probe.log;
    for (auto& at : d.vp->attributes) { const u32 base = d.streams[at.stream]; fprintf(o, "    attribute reg %u stream %u offset %u format %u x%u stride %u index source %u:", at.reg, at.stream, at.offset, at.format, at.components, d.vp->streams[at.stream].stride, d.vp->streams[at.stream].source); for (u32 v = 0; v < 2; v++) { for (u32 k = 0; k < 4; k++) if (const u32 q = base + v * d.vp->streams[at.stream].stride + (at.offset & ~3u) + k * 4; e.mem.valid(q, 4)) fprintf(o, " %08x", e.mem.read<u32>(q)); fprintf(o, ";"); } fprintf(o, "\n"); }
    fprintf(o, "  draw %u x%u prim %x vp %08x fp %08x depth %x%s cull %x blend %d %u %u/%u %u mask %x stencil %08x ref %u,%x,%x does %x %x %x%s frag %d view %.1f %.1f %.1f %.1f %.3f %.3f clip %x %u,%u-%u,%u\n", d.count, d.instances, d.primitive >> 24, name_of(e, d.vp->header), name_of(e, f.header), s.depth_func >> 22, s.depth_write ? "w" : "", s.cull, f.blend, f.color_func, f.color_src, f.color_dst, f.alpha_func, f.mask, s.stencil[0].func, s.stencil[0].ref, s.stencil[0].compare, s.stencil[0].write, s.stencil[0].fail, s.stencil[0].depth_fail, s.stencil[0].pass, s.two_sided ? fmt(", behind %08x ref %u,%x,%x does %x %x %x", s.stencil[1].func, s.stencil[1].ref, s.stencil[1].compare, s.stencil[1].write, s.stencil[1].fail, s.stencil[1].depth_fail, s.stencil[1].pass).c_str() : "", s.fragment_on, s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3], s.viewport[4], s.viewport[5], s.clip_mode >> 28, s.clip[0], s.clip[1], s.clip[2], s.clip[3]);
    auto list = [&](const char* what, const gxp::Program& p, const gxm::Texture* t) { std::set<u32> units; for (auto& i : p.inputs) if (i.coord >= 0) units.insert(i.unit); for (auto& r : p.reads) units.insert(r.unit); for (u32 u : units) if (u < 16) fprintf(o, "    %s %u: %08x %ux%u format %08x type %u mips %u wrap %u %u gamma %u\n", what, u, t[u].data(), t[u].width(), t[u].height(), t[u].format(), t[u].type(), t[u].mips(), t[u].u_mode(), t[u].v_mode(), t[u].w[0] >> 27 & 3); };
    if (u32 n = std::min(d.vp->code->default_uniforms, 24u); n && d.vertex_uniforms) { fprintf(o, "    vertex numbers"); for (u32 i = 0; i < n; i++) fprintf(o, " %g(%08x)", double(e.mem.read<float>(d.vertex_uniforms + i * 4)), e.mem.read<u32>(d.vertex_uniforms + i * 4)); fprintf(o, "\n"); }
    if (u32 n = std::min(f.code->default_uniforms, 24u); n && d.fragment_uniforms) { fprintf(o, "    numbers"); for (u32 i = 0; i < n; i++) fprintf(o, " %g", double(e.mem.read<float>(d.fragment_uniforms + i * 4))); fprintf(o, "\n"); }
    list("texture", *f.code, d.textures); if (d.vertex_textures) list("vertex texture", *d.vp->code, d.vertex_textures);
}
static void probe_save(Env& e, const std::string& to) {
    const auto& s = probe.scene.color; std::vector<u8> px(size_t(s.width) * s.height * 4); gxm::load_surface(e.mem, s, 0, px.data());
    if (FILE* f = fopen(to.c_str(), "wb")) { fprintf(f, "P6 %u %u 255\n", s.width, s.height); for (size_t i = 0; i < px.size(); i += 4) fwrite(&px[i], 1, 3, f); fclose(f); }
}
static void probe_end(Env& e) {
    const auto& s = probe.scene.color; fprintf(probe.log, "end %d\n", probe.n); fflush(probe.log);
    if (probe.scene.has_color && (s.format & 0xF1800000)) { const u32 n = gxm::surface_bytes(s); if (FILE* f = fopen(fmt("%s/%02d-%ux%u-%u-%08x.raw", probe.to.c_str(), probe.n, s.width, s.height, s.stride, s.format).c_str(), "wb")) { fwrite(e.mem.host(s.data, n), 1, n, f); fclose(f); } } // the finer kinds, just as they are
    if (probe.scene.has_color) probe_save(e, fmt("%s/%02d.ppm", probe.to.c_str(), probe.n));
    probe.n++; if (!--probe.left) { fclose(probe.log); probe.log = nullptr; }
}
static u32 begin_scene(Env& e, u32 c, u32, u32 target, u32, u32, u32 sync, Ptr<u32> color, Ptr<u32> depth) {
    Context& x = ctx(e, c); if (x.in_scene) return IN_SCENE;
    x.wider = x.taller = 1;
    gxm::Scene s; s.has_color = surface(e, color, s.color);
    if (s.has_color) { s.width = s.color.width; s.height = s.color.height; }
    auto t = G.targets.find(target); if (t != G.targets.end()) s.samples = t->second.samples; else if (!s.has_color) return BAD_VALUE;
    if (!s.has_color) { s.width = t->second.width; s.height = t->second.height; }
    if (s.samples > 1 && s.has_color && !(color.read(e, 0) & 1) && (s.width > t->second.width || s.height > t->second.height)) { x.taller = 2; x.wider = s.samples > 2 ? 2 : 1; s.samples = 1; } // so it's drawn as what it is: a bigger picture
    if (s.has_color && !gxm::surface_known(s.color.format)) { e.problem(fmt("Drawing onto a surface of format %08x isn't handled yet.", s.color.format)); s.has_color = false; }
    if (depth && depth.read(e, 0)) { float d = Ptr<float>{depth.addr}.read(e, 3); s.depth = d; s.stencil = u8(depth.read(e, 4));
        u32 z = depth.read(e, 0); s.kept = {depth.read(e, 1), z & 0x03EEE000, depth.read(e, 4) >> 8, (z & 0x11000) == 0x11000, (z & 2) != 0, (z & 4) != 0};
        if (!s.kept.data || !s.kept.stride) s.kept.load = s.kept.store = false;
        if ((s.kept.load || s.kept.store) && !gxm::depth_known(s.kept.format)) { e.problem(fmt("Keeping distances of format %08x isn't handled yet.", s.kept.format)); s.kept.load = s.kept.store = false; } }
    logf(Log::Trace, "scene %ux%u at %08x stride %u format %08x, samples %u; distances at %08x stride %u format %08x load %d store %d tiled %d", s.width, s.height, s.color.data, s.color.stride, s.color.format, s.samples, s.kept.data, s.kept.stride, s.kept.format, s.kept.load, s.kept.store, s.kept.tiled);
    if (probing(e)) { probe.scene = s; if (color) fprintf(probe.log, "gamma %x\n", color.read(e)); fprintf(probe.log, "scene %d: %ux%u at %08x x%u; distances %08x load %d keep %d, from %.3f\n", probe.n, s.width, s.height, s.color.data, s.samples, s.kept.data, s.kept.load, s.kept.store, s.depth); }
    // A picture that's halved as it's stored is drawn, and measured, at twice its size each way; four samples of each dot come to the same.
    x.halved = s.has_color && s.samples == 1 && x.taller == 1 && color.read(e, 0) & 1; if (x.halved) { s.samples = 4; s.each = true; }
    x.in_scene = true; x.masked = false; default_view(x.state, s.width / x.wider * (x.halved ? 2 : 1), s.height / x.taller * (x.halved ? 2 : 1));
    if (auto r = renderer(e)) r->begin(s);
    probe.begun = s;
    // Wait for a buffer that's still being shown
    if (Gxm& g = G; sync && g.busy.count(sync) && g.busy[sync] > 0) K.wait(g.uid, [&g, sync](u32& r) { r = 0; return g.busy[sync] <= 0; });
    return 0;
}
static u32 end_scene(Env& e, u32 c, Ptr<u32> vn, Ptr<u32> fn) {
    Context& x = ctx(e, c); if (!x.in_scene) return NOT_IN_SCENE;
    x.in_scene = false; if (auto r = renderer(e)) r->end();
    if (probing(e)) { if (G.renderer) G.renderer->settle(); probe_end(e); }
    // Everything's said to have been seen. (That's always safe: the program may draw more than it needs to, but never leaves out what's there.)
    if (G.renderer) for (auto& [i, only_set] : x.seen.asked) if (e.mem.valid(x.seen.buffer + i * 4, 4)) G.renderer->tell(x.seen.buffer + i * 4, only_set ? 1 : 0x4000);
    x.seen.asked.clear();
    for (auto n : {vn, fn}) if (n && n.read(e)) { if (G.renderer) G.renderer->tell(n.read(e), n.read(e, 1)); else e.mem.write<u32>(n.read(e), n.read(e, 1)); }
    return 0;
}
static u32 draw_with(Env& e, Context& x, u32 prim, u32 format, u32 indices, u32 count, u32 instances);
static u32 do_draw(Env& e, u32 c, u32 prim, u32 format, u32 indices, u32 count, u32 instances) {
    Context& x = ctx(e, c);
    if (x.records) { if (!x.recording) return NOT_IN_SCENE; auto list = std::move(x.list); list->push_back({x, prim, format, indices, count, instances}); x.list = std::move(list); return 0; }
    if (!x.in_scene) return NOT_IN_SCENE;
    return draw_with(e, x, prim, format, indices, count, instances);
}
static u32 draw_with(Env& e, Context& x, u32 prim, u32 format, u32 indices, u32 count, u32 instances) {
    auto v = G.vps.find(x.draw_vp ? x.draw_vp : x.prepared[0].program ? x.prepared[0].program : x.vp); auto f = G.fps.find(x.prepared[1].program ? x.prepared[1].program : x.fp); if (v == G.vps.end() || f == G.fps.end()) return NO_PROGRAM;
    static const double blind = [] { const char* b = getenv("VITAMINK_BLIND"); return !b ? 0. : atof(b) <= 1 ? 1e9 : atof(b); }(); // for testing the rest at full speed, on a machine whose graphics are slow: draws nothing until then, or ever
    auto r = renderer(e); if (!r || !count || (blind > 0 && double(K.now()) / 1e6 < blind) || K.now() < e.blind_until) return 0;
    gxm::Draw d{prim, format, indices, count, instances, &v->second, &f->second, {}, x.vertex_uniforms, x.fragment_uniforms, x.vertex_blocks, x.fragment_blocks, {}, &x.state, x.vertex_textures};
    auto& [pv, pf] = x.prepared; if (pv.program) { d.vertex_uniforms = pv.uniforms; d.vertex_blocks = pv.blocks; d.vertex_textures = pv.textures; } if (pf.program) { d.fragment_uniforms = pf.uniforms; d.fragment_blocks = pf.blocks; }
    gxm::State big; if (x.taller > 1) { // measured in pixels of the smaller size
        big = x.state; if (big.viewport_on) { big.viewport[0] *= float(x.wider); big.viewport[1] *= float(x.wider); big.viewport[2] *= float(x.taller); big.viewport[3] *= float(x.taller); }
        big.clip[0] *= x.wider; big.clip[1] *= x.taller; big.clip[2] = big.clip[2] * x.wider + x.wider - 1; big.clip[3] = big.clip[3] * x.taller + x.taller - 1; d.state = &big; }
    if (x.halved) { big = x.state; for (int i = 0; i < 4; i++) { if (big.viewport_on) big.viewport[i] *= .5f; big.clip[i] /= 2; } d.state = &big; }
    if (f->second.sets_mask || x.masked) { if (d.state != &big) { big = x.state; d.state = &big; } cover(big, f->second.sets_mask); x.masked = true; }
    std::copy(std::begin(x.streams), std::end(x.streams), d.streams); std::copy(std::begin(pf.program ? pf.textures : x.textures), std::end(pf.program ? pf.textures : x.textures), d.textures);
    const bool alone = probing(e) && probe.step == probe.n && probe.scene.has_color;
    if (alone) { r->end(); r->settle(); const auto& s = probe.scene.color; std::memset(e.mem.host(s.data, gxm::surface_bytes(s)), 0, gxm::surface_bytes(s)); r->begin(probe.begun); }
    if (probing(e)) probe_draw(e, d);
    r->draw(d); if (alone) { r->end(); r->settle(); probe_save(e, fmt("%s/step%03d.ppm", probe.to.c_str(), probe.steps++)); r->begin(probe.begun); }
    if (x.seen.on && x.seen.buffer) x.seen.asked[x.seen.index] = x.seen.only_set; return 0;
}
// ---- Lists: what's drawn on a context that only records, to be done later within a scene, as often as it's wanted
static u32 create_recorder(Env& e, Ptr<u32> p, Ptr<u32> out) {
    if (!p || !out) return BAD_POINTER;
    u32 h = G.handle(e); Context& x = G.contexts[h] = {}; x.records = true; x.commands = p.read(e, 6); x.room[0] = {p.read(e, 8), p.read(e, 9), 0}; x.room[1] = {p.read(e, 10), p.read(e, 11), 0}; out.write(e, h); return 0;
}
static u32 begin_list(Env& e, u32 c) {
    Context& x = ctx(e, c); if (!x.records) return BAD_VALUE;
    if (x.recording) return IN_SCENE;
    x.state = {}; x.prepared[0] = x.prepared[1] = {}; x.vp = x.fp = x.vertex_uniforms = x.fragment_uniforms = 0; std::fill(std::begin(x.streams), std::end(x.streams), 0); x.seen = {}; // it starts afresh each time
    x.state.viewport[0] = NAN; x.state.clip[2] = ~0u; // whatever isn't said is as it is where the list's carried out
    x.recording = true; x.list = std::make_shared<std::vector<Recorded>>(); return 0;
}
static u32 end_list(Env& e, u32 c, Ptr<u32> out) {
    Context& x = ctx(e, c); if (!x.records || !out) return BAD_POINTER;
    if (!x.recording) return NOT_IN_SCENE;
    x.recording = false; Gxm& g = G; const u32 id = g.next_list++; g.lists[id] = {c, x.commands, std::move(x.list)}; while (g.lists.size() > 4096) g.lists.erase(g.lists.begin());
    for (u32 i = 0; i < 8; i++) out.write(e, i == 0 ? id : i == 1 ? 0x4C495354u : 0, i);
    return 0;
}
static u32 carry_out(Env& e, u32 c, Ptr<u32> p) {
    Context& x = ctx(e, c); if (!p) return BAD_POINTER;
    if (!x.in_scene) return NOT_IN_SCENE;
    auto it = G.lists.find(p.read(e)); if (it == G.lists.end() || p.read(e, 1) != 0x4C495354) return BAD_VALUE;
    auto draws = it->second.draws;
    for (const Recorded& r : *draws) {
        Context y = r.x; y.in_scene = true; y.wider = x.wider; y.taller = x.taller; y.halved = x.halved; y.masked = x.masked; if (!y.seen.buffer) { y.seen.buffer = x.seen.buffer; y.seen.stride = x.seen.stride; }
        if (std::isnan(y.state.viewport[0])) std::copy(std::begin(x.state.viewport), std::end(x.state.viewport), y.state.viewport);
        if (y.state.clip[2] == ~0u) { y.state.clip_mode = x.state.clip_mode; std::copy(std::begin(x.state.clip), std::end(x.state.clip), y.state.clip); }
        y.seen.asked.clear(); draw_with(e, y, r.prim, r.format, r.indices, r.count, r.instances); x.masked = y.masked; for (auto& [k, v] : y.seen.asked) x.seen.asked[k] = v;
    }
    return 0;
}
static u32 new_room(Env& e, u32 c, u32 which, u32 at, u32 size) {
    Context& x = ctx(e, c); if (!x.records) return BAD_VALUE;
    if (which < 2) { x.room[which] = {at, size, 0}; return 0; }
    for (auto i = G.lists.begin(); i != G.lists.end();) if (at && i->second.commands == at) i = G.lists.erase(i); else ++i; // it's about to be recorded over
    x.commands = at; return 0;
}
static u32 draw(Env& e, u32 c, u32 prim, u32 format, u32 indices, u32 count) { return do_draw(e, c, prim, format, indices, count, 1); }
static void set_stencil(Env& e, u32 c, u32 back, u32 func, u32 fail, u32 depth_fail, u32 pass, u32 compare, u32 write) {
    auto& s = st(e, c).stencil[back]; s.func = func; s.fail = fail; s.depth_fail = depth_fail; s.pass = pass; s.compare = u8(compare); s.write = u8(write);
}

// ---- Textures: the control words are the hardware's own
static gxm::Texture tex(Env& e, Ptr<u32> p) { gxm::Texture t; for (u32 i = 0; i < 4; i++) t.w[i] = p.read(e, i); return t; }
static void bits(Env& e, Ptr<u32> p, u32 word, u32 at, u32 n, u32 v) { u32 m = ((1u << n) - 1) << at; p.write(e, (p.read(e, word) & ~m) | (v << at & m), word); }
// Textures kept in rows or tiles can only repeat, clamp, or mirror once and clamp.
static u32 set_mode(Env& e, Ptr<u32> p, u32 at, u32 v) { u32 k = tex(e, p).type(); bool swizzled = k == gxm::Texture::Swizzled || k == gxm::Texture::SwizzledArbitrary || tex(e, p).cube(); if (v > 7 || (!swizzled && v != 0 && v != 2 && v != 3)) return BAD_VALUE; bits(e, p, 0, at, 3, v); return 0; }
template <u32 TYPE> static u32 texture_init(Env& e, Ptr<u32> p, u32 data, u32 format, u32 w, u32 h, u32 last) {
    if (!p) return BAD_POINTER;
    if (!w || !h || w > 4096 || h > 4096) return BAD_VALUE;
    for (u32 i = 0; i < 4; i++) p.write(e, 0, i);
    bool cube = TYPE == gxm::Texture::Swizzled || TYPE == gxm::Texture::Cube;
    if (cube) { if ((w & (w - 1)) || (h & (h - 1))) return BAD_VALUE; bits(e, p, 1, 0, 4, u32(std::lround(std::log2(h)))); bits(e, p, 1, 16, 4, u32(std::lround(std::log2(w)))); }
    else { bits(e, p, 1, 0, 12, h - 1); bits(e, p, 1, 12, 12, w - 1); }
    if (TYPE == gxm::Texture::Tiled && last > 1) return BAD_VALUE;
    bits(e, p, 0, 3, 3, 2); bits(e, p, 0, 6, 3, 2); // clamped
    if constexpr (TYPE == gxm::Texture::LinearStrided) { if (last & 3 || !last) return BAD_VALUE; u32 s = last / 4 - 1; bits(e, p, 0, 9, 3, s); bits(e, p, 0, 17, 10, s >> 3); bits(e, p, 0, 1, 2, s >> 13); }
    else { bits(e, p, 0, 17, 4, last - 1); bits(e, p, 0, 21, 6, 31); }
    bits(e, p, 0, 31, 1, format >> 31); bits(e, p, 1, 24, 5, format >> 24); bits(e, p, 1, 29, 3, TYPE); bits(e, p, 3, 28, 3, format >> 12); bits(e, p, 3, 31, 1, 1);
    p.write(e, data & ~3u, 2); return 0;
}
static u32 stride_of(const gxm::Texture& t) { return t.type() == gxm::Texture::LinearStrided ? t.stride() : 0; }

// ---- Precomputed state, which we keep in the memory that the program gives for it: the textures that its shader uses, then
// its buffers' addresses; or a draw's streams. No more than that, as programs set aside what the real library would need.
static u32 pre_init(Env& e, Ptr<u32> s, u32 program, u32 mem) { if (!s) return BAD_POINTER; s.write(e, program); s.write(e, 0, 1); s.write(e, mem, 2); return 0; }
static const gxp::Program* pre_code(Env& e, u32 id) { auto v = G.vps.find(id); if (v != G.vps.end()) return v->second.code.get(); auto f = G.fps.find(id); return f != G.fps.end() ? f->second.code.get() : nullptr; }
static u32 pre_size(const gxp::Program& c) { return std::max(16u, u32(c.textures_used.size() * 16 + c.buffers_used.size() * 4)); }
static u32 place(const std::vector<u8>& used, u32 i) { for (u32 k = 0; k < used.size(); k++) if (used[k] == i) return k; return ~0u; }
static u32 pre_state(Env& e, Ptr<u32> s, u32 program, u32 mem) { auto c = pre_code(e, program); if (!c) return NO_PROGRAM; if (mem) std::memset(e.mem.host(mem, pre_size(*c)), 0, pre_size(*c)); return pre_init(e, s, program, mem); }
static u32 pre_texture(Env& e, Ptr<u32> s, u32 i, u32 t) {
    if (i > 15) return BAD_VALUE;
    auto c = pre_code(e, s.read(e)); if (!c) return NO_PROGRAM;
    if (u32 k = place(c->textures_used, i); k != ~0u) std::memcpy(e.mem.host(s.read(e, 2) + k * 16, 16), e.mem.host(t, 16), 16); // (the rest aren't looked at)
    return 0;
}
static u32 pre_buffer(Env& e, Ptr<u32> s, u32 i, u32 p) {
    if (i >= BLOCKS) return BAD_VALUE;
    auto c = pre_code(e, s.read(e)); if (!c) return NO_PROGRAM;
    if (u32 k = place(c->buffers_used, i); k != ~0u) e.mem.write<u32>(s.read(e, 2) + u32(c->textures_used.size()) * 16 + k * 4, p);
    return 0;
}
static void take_state(Env& e, Context::Prepared& p, Ptr<u32> s) {
    if (!s) { p.program = 0; return; }
    p.program = s.read(e); p.uniforms = s.read(e, 1); auto& textures = p.textures; auto& buffers = p.blocks; auto c = pre_code(e, p.program); if (!c) return;
    u32 at = s.read(e, 2); for (u32 i : c->textures_used) { textures[i] = tex(e, {at}); at += 16; }
    std::fill(buffers, buffers + BLOCKS, 0); for (u32 i : c->buffers_used) { buffers[i] = e.mem.read<u32>(at); at += 4; }
}
// The lists have a place for each number, whether or not the shader uses it.
static u32 set_all_blocks(Env& e, Ptr<u32> s, Ptr<u32> all) {
    auto c = pre_code(e, s.read(e)); if (!c) return NO_PROGRAM;
    for (u32 i = 0; i < c->buffers_used.size(); i++) e.mem.write<u32>(s.read(e, 2) + u32(c->textures_used.size()) * 16 + i * 4, all.read(e, c->buffers_used[i]));
    return 0;
}
static u32 set_all_textures(Env& e, Ptr<u32> s, u32 all) {
    auto c = pre_code(e, s.read(e)); if (!c) return NO_PROGRAM;
    for (u32 i = 0; i < c->textures_used.size(); i++) std::memcpy(e.mem.host(s.read(e, 2) + i * 16, 16), e.mem.host(all + c->textures_used[i] * 16, 16), 16);
    return 0;
}

// Copying pictures about without drawing. It's done here and now, once everything asked for before it has been drawn.
struct Plane { u32 format, layout, base; i32 x, y, stride; };
static u32 plane_bits(u32 f) { switch (f >> 16) { case 0: return 8; case 1: case 2: case 3: case 4: case 7: case 8: case 9: case 10: case 15: return 16; case 5: return 24; case 6: case 13: case 17: return 32; case 18: return 64; case 19: return 128; } return 0; }
static u32 plane_at(const Plane& p, u32 bytes, u32 x, u32 y) {
    if (p.layout == 0x00400000) { const u32 w = u32(std::abs(p.stride)) / bytes; return p.base + ((y / 32 * (w / 32) + x / 32) * 1024 + (y % 32) * 32 + x % 32) * bytes; }
    if (p.layout == 0x00800000) { u32 w = u32(std::abs(p.stride)) / bytes, n = 0; while (w > 1) w >>= 1, n++; u32 m = 0; for (u32 i = 0; i < 16; i++) m |= (y >> i & 1) << (i * 2) | (x >> i & 1) << (i * 2 + 1); (void)n; return p.base + m * bytes; }
    return u32(i32(p.base) + i32(y) * p.stride) + x * bytes;
}
static u32 plane_colour(u32 f, const u8* d) { // as R, G, B, A bytes
    u16 h; u32 v; auto x5 = [](u32 c) { return c << 3 | c >> 2; }; auto x6 = [](u32 c) { return c << 2 | c >> 4; };
    switch (f >> 16) {
    case 0: return d[0] | 0xFF000000; case 4: return d[0] | u32(d[1]) << 8 | 0xFF000000; case 5: return d[0] | u32(d[1]) << 8 | u32(d[2]) << 16 | 0xFF000000;
    case 1: std::memcpy(&h, d, 2); return (h & 15) * 17u | (h >> 4 & 15) * 17u << 8 | (h >> 8 & 15) * 17u << 16 | u32(h >> 12) * 17 << 24;
    case 2: std::memcpy(&h, d, 2); return x5(h & 31) | x5(h >> 5 & 31) << 8 | x5(h >> 10 & 31) << 16 | (h >> 15 ? 0xFF000000 : 0);
    case 3: std::memcpy(&h, d, 2); return x5(h & 31) | x6(h >> 5 & 63) << 8 | x5(h >> 11) << 16 | 0xFF000000;
    case 13: std::memcpy(&v, d, 4); return (v >> 2 & 255) | (v >> 12 & 255) << 8 | (v >> 22 & 255) << 16 | (v >> 30) * 85 << 24;
    default: std::memcpy(&v, d, 4); return v; }
}
static void plane_put(u32 f, u8* d, u32 c) {
    const u32 r = c & 255, g = c >> 8 & 255, b = c >> 16 & 255, a = c >> 24; u16 h; u32 v;
    switch (f >> 16) {
    case 0: d[0] = u8(r); return; case 4: d[0] = u8(r); d[1] = u8(g); return; case 5: d[0] = u8(r); d[1] = u8(g); d[2] = u8(b); return;
    case 1: h = u16(r >> 4 | (g >> 4) << 4 | (b >> 4) << 8 | (a >> 4) << 12); std::memcpy(d, &h, 2); return;
    case 2: h = u16(r >> 3 | (g >> 3) << 5 | (b >> 3) << 10 | (a >> 7) << 15); std::memcpy(d, &h, 2); return;
    case 3: h = u16(r >> 3 | (g >> 2) << 5 | (b >> 3) << 11); std::memcpy(d, &h, 2); return;
    case 13: v = r * 1023 / 255 | (g * 1023 / 255) << 10 | (b * 1023 / 255) << 20 | (a >> 6) << 30; std::memcpy(d, &v, 4); return;
    default: std::memcpy(d, &c, 4); }
}
static u32 plane_copy(Env& e, u32 w, u32 h, const Plane& s, const Plane& d, u32 half, u32 key, u32 key_mask, u32 key_mode, u32 note) {
    const u32 sb = plane_bits(s.format) / 8, db = plane_bits(d.format) / 8; auto known = [](u32 f) { f >>= 16; return f <= 6 || f == 13; };
    if (!sb || !db || w > 4096 || h > 4096 || (s.format != d.format && !(known(s.format) && known(d.format))) || (half && !known(s.format))) { e.problem(fmt("a picture couldn't be copied (from %08x to %08x)", s.format, d.format)); return 0; }
    if (e.gxm && G.renderer) G.renderer->settle();
    for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) {
        u8* to = e.mem.host(plane_at(d, db, u32(d.x) + x, u32(d.y) + y), db);
        if (half) { u32 sum[4]{}; for (u32 k = 0; k < 4; k++) { u32 c = plane_colour(s.format, e.mem.host(plane_at(s, sb, u32(s.x) + x * 2 + (k & 1), u32(s.y) + y * 2 + (k >> 1)), sb)); for (u32 i = 0; i < 4; i++) sum[i] += c >> (i * 8) & 255; } u32 c = 0; for (u32 i = 0; i < 4; i++) c |= (sum[i] + 2) / 4 << (i * 8); plane_put(d.format, to, c); continue; }
        const u8* from = e.mem.host(plane_at(s, sb, u32(s.x) + x, u32(s.y) + y), sb);
        if (key_mode) { u32 v = 0; std::memcpy(&v, from, std::min(sb, 4u)); if (((v & key_mask) == (key & key_mask)) != (key_mode == 1)) continue; }
        if (s.format == d.format) std::memmove(to, from, sb); else plane_put(d.format, to, plane_colour(s.format, from));
    }
    if (note) e.mem.write<u32>(e.mem.read<u32>(note), e.mem.read<u32>(note + 4));
    return 0;
}

void register_gxm(Hle& h) {
    const char* X = "SceGxm";
    h.add_internal(SVC_NEXT_FLIP, next_flip);
    h.add(X, "sceGxmTransferCopy", +[](Env& e, u32 w, u32 h, u32 key, u32 mask, Args a) -> u32 {
        u32 v[16]; for (u32& x : v) x = a.word(); // mode; from: format, layout, address, x, y, stride; to: the same; sync object, flags, notification
        return plane_copy(e, w, h, {v[1], v[2], v[3], i32(v[4]), i32(v[5]), i32(v[6])}, {v[7], v[8], v[9], i32(v[10]), i32(v[11]), i32(v[12])}, false, key, mask, v[0], v[15]); });
    h.add(X, "sceGxmTransferDownscale", +[](Env& e, u32 f, u32 at, u32 x, u32 y, Args a) -> u32 {
        u32 v[11]; for (u32& q : v) q = a.word(); // width, height, stride; to: format, address, x, y, stride; sync object, flags, notification
        return plane_copy(e, v[0] / 2, v[1] / 2, {f, 0, at, i32(x), i32(y), i32(v[2])}, {v[3], 0, v[4], i32(v[5]), i32(v[6]), i32(v[7])}, true, 0, 0, 0, v[10]); });
    h.add(X, "sceGxmTextureSetLodMin", +[](Env&, u32, u32) { return 0u; }); // (the smallest of its sizes to use: none are left out)
    h.add(X, "sceGxmInitialize", initialise);
    h.add(X, "sceGxmTerminate", terminate);
    h.add(X, "sceGxmDisplayQueueAddEntry", add_flip);
    h.add(X, "sceGxmDisplayQueueFinish", finish_flips);
    h.add(X, "sceGxmSyncObjectCreate", +[](Env& e, Ptr<u32> p) { p.write(e, G.handle(e)); return 0u; });
    h.add(X, "sceGxmSyncObjectDestroy", +[](Env& e, u32 s) { G.busy.erase(s); G.spare.push_back(s); return 0u; });
    h.add(X, "sceGxmGetNotificationRegion", +[](Env& e) { return e.gxm ? G.notifications : 0u; });
    h.add(X, "sceGxmMapMemory", +[](Env& e, u32 p, u32 n, u32) { return e.mem.valid(p, n) ? 0u : u32(BAD_POINTER); });
    h.add(X, "sceGxmUnmapMemory sceGxmUnmapVertexUsseMemory sceGxmUnmapFragmentUsseMemory", +[](Env&, u32) { return 0u; });
    h.add(X, "sceGxmMapVertexUsseMemory sceGxmMapFragmentUsseMemory", +[](Env& e, u32 p, u32 n, Ptr<u32> off) { if (!e.mem.valid(p, n)) return u32(BAD_POINTER); if (off) off.write(e, 0x1000); return 0u; });
    // Until the graphics chip has something to say, which here is once a picture. (Final Fantasy X-2 looks at which lights can be seen each time.)
    h.add("SceGxm", "sceGxmWaitEvent", +[](Env& e) { const u64 was = e.flips; K.poll_every(1000, [&e, was](u32& r) { r = 0; return e.flips != was; }); return 0u; });
    h.add(X, "sceGxmFinish", +[](Env& e, u32) { gxm::Renderer* d = e.gxm ? G.renderer.get() : nullptr; if (!d) return; d->tell(0, 0); const u64 to = d->asked(); if (d->finished() < to) K.poll_every(200, [d, to](u32&) { return d->finished() >= to; }); });
    h.add(X, "sceGxmNotificationWait", +[](Env& e, Ptr<u32> n) -> u32 {
        const u32 at = n.read(e), want = n.read(e, 1); gxm::Renderer* d = e.gxm ? G.renderer.get() : nullptr; if (!d || !e.mem.valid(at, 4) || e.mem.read<u32>(at) == want) return 0;
        const u64 to = d->asked(); if (d->finished() >= to) return 0; // (nothing's coming that would change it)
        K.poll_every(200, [&e, d, at, want, to](u32& r) { r = 0; return e.mem.read<u32>(at) == want || d->finished() >= to; }); return 0; });
    h.add(X, "sceGxmPadHeartbeat sceGxmPadTriggerGpuPaTrace sceGxmPushUserMarker sceGxmPopUserMarker sceGxmSetUserMarker sceGxmTransferFinish sceGxmSetYuvProfile sceGxmMidSceneFlush", +[](Env&) { return 0u; });

    auto create = +[](Env& e, u32, Ptr<u32> out) { u32 c = G.handle(e); G.contexts[c] = {}; out.write(e, c); return 0u; };
    h.add(X, "sceGxmCreateContext", create);
    h.add(X, "sceGxmDestroyContext", +[](Env& e, u32 c) { if (!G.contexts.erase(c)) return u32(BAD_VALUE); G.spare.push_back(c); return 0u; });
    h.add(X, "sceGxmGetRenderTargetMemSize", +[](Env& e, u32, Ptr<u32> n) { n.write(e, 0x10000); return 0u; });
    h.add(X, "sceGxmCreateRenderTarget", +[](Env& e, u32 p, Ptr<u32> out) { u32 t = G.handle(e); G.targets[t] = {e.mem.read<u16>(p + 4), e.mem.read<u16>(p + 6), 1u << std::min<u32>(2, e.mem.read<u16>(p + 10)), e.mem.read<u32>(p + 16)}; out.write(e, t); return 0u; });
    h.add(X, "sceGxmRenderTargetGetDriverMemBlock", +[](Env& e, u32 t, Ptr<u32> out) -> u32 { auto it = G.targets.find(t); if (it == G.targets.end() || !out) return BAD_POINTER; out.write(e, it->second.block); return 0; });
    h.add(X, "sceGxmProgramIsNativeColorUsed", +[](Env&, u32) { return 0u; }); // (how a program is marked as needing this isn't known)
    h.add(X, "sceGxmDestroyRenderTarget", +[](Env& e, u32 t) { if (!G.targets.erase(t)) return u32(BAD_VALUE); G.spare.push_back(t); return 0u; });
    h.add(X, "sceGxmBeginScene", begin_scene);
    h.add(X, "sceGxmEndScene", end_scene);
    h.add(X, "sceGxmDraw", draw);
    h.add(X, "sceGxmCreateDeferredContext", create_recorder); h.add(X, "sceGxmBeginCommandList", begin_list); h.add(X, "sceGxmEndCommandList", end_list); h.add(X, "sceGxmExecuteCommandList", carry_out);
    h.add(X, "sceGxmDestroyDeferredContext", +[](Env& e, u32 c) { if (!ctx(e, c).records) return u32(BAD_VALUE); G.contexts.erase(c); G.spare.push_back(c); return 0u; });
    h.add(X, "sceGxmSetDeferredContextVertexBuffer", +[](Env& e, u32 c, u32 at, u32 n) { return new_room(e, c, 0, at, n); }); h.add(X, "sceGxmSetDeferredContextFragmentBuffer", +[](Env& e, u32 c, u32 at, u32 n) { return new_room(e, c, 1, at, n); }); h.add(X, "sceGxmSetDeferredContextVdmBuffer", +[](Env& e, u32 c, u32 at, u32 n) { return new_room(e, c, 2, at, n); });
    h.add(X, "sceGxmGetDeferredContextVertexBuffer", +[](Env& e, u32 c, Ptr<u32> out) { auto& m = ctx(e, c).room[0]; out.write(e, m.at + m.used); return 0u; }); h.add(X, "sceGxmGetDeferredContextFragmentBuffer", +[](Env& e, u32 c, Ptr<u32> out) { auto& m = ctx(e, c).room[1]; out.write(e, m.at + m.used); return 0u; }); h.add(X, "sceGxmGetDeferredContextVdmBuffer", +[](Env& e, u32 c, Ptr<u32> out) { out.write(e, ctx(e, c).commands); return 0u; });
    h.add(X, "sceGxmDrawInstanced", +[](Env& e, u32 c, u32 prim, u32 format, u32 indices, u32 count, u32 wrap) { if (!wrap) return u32(BAD_VALUE); return do_draw(e, c, prim, format, indices, std::min(count, wrap), std::max(1u, count / wrap)); });

    // State
    h.add(X, "sceGxmSetVertexProgram", +[](Env& e, u32 c, u32 p) { ctx(e, c).vp = p; });
    h.add(X, "sceGxmSetFragmentProgram", +[](Env& e, u32 c, u32 p) { ctx(e, c).fp = p; });
    h.add(X, "sceGxmReserveVertexDefaultUniformBuffer", +[](Env& e, u32 c, Ptr<u32> out) { Context& x = ctx(e, c); auto v = G.vps.find(x.vp); if (v == G.vps.end()) return u32(NO_PROGRAM); u32 a = G.reserve(x, 0, v->second.code->default_uniforms * 4 + 16); x.vertex_uniforms = a; out.write(e, a); return a ? 0u : 0x805B000Bu; });
    h.add(X, "sceGxmReserveFragmentDefaultUniformBuffer", +[](Env& e, u32 c, Ptr<u32> out) { Context& x = ctx(e, c); auto v = G.fps.find(x.fp); if (v == G.fps.end()) return u32(NO_PROGRAM); u32 a = G.reserve(x, 1, v->second.code->default_uniforms * 4 + 16); x.fragment_uniforms = a; out.write(e, a); return a ? 0u : 0x805B000Bu; });
    h.add(X, "sceGxmSetVertexDefaultUniformBuffer", +[](Env& e, u32 c, u32 p) { ctx(e, c).vertex_uniforms = p; return 0u; });
    h.add(X, "sceGxmSetFragmentDefaultUniformBuffer", +[](Env& e, u32 c, u32 p) { ctx(e, c).fragment_uniforms = p; return 0u; });
    h.add(X, "sceGxmSetUniformDataF", set_uniform);
    h.add(X, "sceGxmSetVertexStream", +[](Env& e, u32 c, u32 i, u32 p) { if (i > 15) return u32(BAD_VALUE); ctx(e, c).streams[i] = p; return 0u; });
    h.add(X, "sceGxmSetFragmentTexture", +[](Env& e, u32 c, u32 i, Ptr<u32> t) { if (i > 15) return u32(BAD_VALUE); if (!t) return u32(BAD_POINTER); ctx(e, c).textures[i] = tex(e, t); return 0u; });
    h.add(X, "sceGxmSetVertexTexture", +[](Env& e, u32 c, u32 i, Ptr<u32> t) { if (i > 15) return u32(BAD_VALUE); if (!t) return u32(BAD_POINTER); ctx(e, c).vertex_textures[i] = tex(e, t); return 0u; });
    h.add(X, "sceGxmSetFrontDepthFunc", +[](Env& e, u32 c, u32 v) { st(e, c).depth_func = v; });
    h.add(X, "sceGxmSetFrontDepthWriteEnable", +[](Env& e, u32 c, u32 v) { st(e, c).depth_write = !v; });
    h.add(X, "sceGxmSetFrontFragmentProgramEnable", +[](Env& e, u32 c, u32 v) { st(e, c).fragment_on = !v; });
    h.add(X, "sceGxmSetFrontPolygonMode", +[](Env& e, u32 c, u32 v) { st(e, c).polygon = v; });
    h.add(X, "sceGxmSetFrontDepthBias", +[](Env& e, u32 c, i32 f, i32 u) { st(e, c).bias_factor = f; st(e, c).bias_units = u; });
    h.add(X, "sceGxmSetFrontStencilRef", +[](Env& e, u32 c, u32 v) { st(e, c).stencil[0].ref = u8(v); });
    h.add(X, "sceGxmSetBackStencilRef", +[](Env& e, u32 c, u32 v) { st(e, c).stencil[1].ref = u8(v); });
    h.add(X, "sceGxmSetFrontStencilFunc", +[](Env& e, u32 c, u32 f, u32 a, u32 b, u32 p, u32 cm, u32 wm) { set_stencil(e, c, 0, f, a, b, p, cm, wm); });
    h.add(X, "sceGxmSetBackStencilFunc", +[](Env& e, u32 c, u32 f, u32 a, u32 b, u32 p, u32 cm, u32 wm) { set_stencil(e, c, 1, f, a, b, p, cm, wm); });
    h.add(X, "sceGxmSetTwoSidedEnable", +[](Env& e, u32 c, u32 v) { st(e, c).two_sided = v; });
    h.add(X, "sceGxmSetCullMode", +[](Env& e, u32 c, u32 v) { st(e, c).cull = v & 3; });
    h.add(X, "sceGxmSetViewportEnable", +[](Env& e, u32 c, u32 v) { st(e, c).viewport_on = !v; });
    h.add(X, "sceGxmSetViewport", +[](Env& e, u32 c, float a, float b, float d, float f, float g, float i) { const float v[6] = {a, b, d, f, g, i}; std::memcpy(st(e, c).viewport, v, 24); });
    h.add(X, "sceGxmSetRegionClip", +[](Env& e, u32 c, u32 mode, u32 x0, u32 y0, u32 x1, u32 y1) { auto& s = st(e, c); s.clip_mode = mode; s.clip[0] = x0; s.clip[1] = y0; s.clip[2] = x1; s.clip[3] = y1; });
    h.add(X, "sceGxmSetDefaultRegionClipAndViewport", +[](Env& e, u32 c, u32 x, u32 y) { default_view(st(e, c), x + 1, y + 1); });
    // The back face's own versions of these aren't used, nor are the rest.
    h.add(X, "sceGxmSetBackDepthFunc sceGxmSetBackDepthWriteEnable sceGxmSetBackFragmentProgramEnable sceGxmSetBackPolygonMode sceGxmSetFrontPointLineWidth sceGxmSetBackPointLineWidth sceGxmSetFrontLineFillLastPixelEnable sceGxmSetBackLineFillLastPixelEnable sceGxmSetWClampEnable sceGxmSetWBufferEnable sceGxmSetBackDepthBias sceGxmSetBackVisibilityTestEnable sceGxmSetBackVisibilityTestIndex sceGxmSetBackVisibilityTestOp", +[](Env&) {});
    h.add(X, "sceGxmSetVisibilityBuffer", +[](Env& e, u32 c, u32 p, u32 stride) { auto& s = ctx(e, c).seen; s.buffer = p; s.stride = stride; return 0u; });
    h.add(X, "sceGxmSetFrontVisibilityTestEnable", +[](Env& e, u32 c, u32 on) { ctx(e, c).seen.on = on != 0; });
    h.add(X, "sceGxmSetFrontVisibilityTestIndex", +[](Env& e, u32 c, u32 i) { ctx(e, c).seen.index = i & 0x3FFF; });
    h.add(X, "sceGxmSetFrontVisibilityTestOp", +[](Env& e, u32 c, u32 op) { ctx(e, c).seen.only_set = op != 0; });
    h.add(X, "sceGxmSetWClampValue", +[](Env&, u32, float) {});

    // The shader patcher
    h.add(X, "sceGxmShaderPatcherCreate", +[](Env& e, Ptr<u32> p, Ptr<u32> out) { u32 s = G.handle(e); G.user_data[s] = p.read(e); out.write(e, s); return 0u; });
    h.add(X, "sceGxmShaderPatcherDestroy", +[](Env& e, u32 s) { if (!G.user_data.erase(s)) return u32(BAD_VALUE); G.spare.push_back(s); return 0u; });
    h.add(X, "sceGxmShaderPatcherSetUserData", +[](Env& e, u32 s, u32 v) { G.user_data[s] = v; return 0u; });
    h.add(X, "sceGxmShaderPatcherGetUserData", +[](Env& e, u32 s) { return G.user_data[s]; });
    h.add(X, "sceGxmShaderPatcherRegisterProgram", +[](Env& e, u32, u32 prog, Ptr<u32> id) { if (!prog) return u32(BAD_POINTER);
        if (static const char* dir = getenv("VITAMINK_SHADERS"); dir) { u32 n = e.mem.read<u32>(prog + 8); const u8* p = e.mem.host(prog, n); if (FILE* f = fopen(fmt("%s/%08x.gxp", dir, name_of(e, prog)).c_str(), "wb")) { fwrite(p, 1, n, f); fclose(f); } } // for working on them
        u32 i = G.handle(e); G.programs[i] = prog; id.write(e, i); return 0u; });
    h.add(X, "sceGxmShaderPatcherUnregisterProgram sceGxmShaderPatcherForceUnregisterProgram", +[](Env& e, u32, u32 id) { if (!G.programs.erase(id)) return u32(BAD_VALUE); G.spare.push_back(id); return 0u; });
    h.add(X, "sceGxmShaderPatcherGetProgramFromId", +[](Env& e, u32 id) { auto it = G.programs.find(id); return it == G.programs.end() ? 0u : it->second; });
    h.add(X, "sceGxmShaderPatcherCreateVertexProgram", create_vp);
    h.add(X, "sceGxmShaderPatcherCreateFragmentProgram", create_fp);
    h.add(X, "sceGxmShaderPatcherCreateMaskUpdateFragmentProgram", mask_fp);
    h.add(X, "sceGxmShaderPatcherReleaseVertexProgram", +[](Env& e, u32, u32 p) { return release(e, G.vps, p); });
    h.add(X, "sceGxmShaderPatcherReleaseFragmentProgram", +[](Env& e, u32, u32 p) { return release(e, G.fps, p); });
    h.add(X, "sceGxmShaderPatcherGetVertexProgramRefCount", +[](Env& e, u32, u32 p, Ptr<u32> n) { auto it = G.vps.find(p); if (it == G.vps.end() || !n) return u32(BAD_VALUE); n.write(e, it->second.refs); return 0u; });
    h.add(X, "sceGxmShaderPatcherGetFragmentProgramRefCount", +[](Env& e, u32, u32 p, Ptr<u32> n) { auto it = G.fps.find(p); if (it == G.fps.end() || !n) return u32(BAD_VALUE); n.write(e, it->second.refs); return 0u; });
    h.add(X, "sceGxmShaderPatcherAddRefVertexProgram", +[](Env& e, u32, u32 p) { auto it = G.vps.find(p); if (it == G.vps.end()) return u32(BAD_VALUE); it->second.refs++; return 0u; });
    h.add(X, "sceGxmShaderPatcherAddRefFragmentProgram", +[](Env& e, u32, u32 p) { auto it = G.fps.find(p); if (it == G.fps.end()) return u32(BAD_VALUE); it->second.refs++; return 0u; });
    h.add(X, "sceGxmShaderPatcherGetHostMemAllocated sceGxmShaderPatcherGetBufferMemAllocated sceGxmShaderPatcherGetVertexUsseMemAllocated sceGxmShaderPatcherGetFragmentUsseMemAllocated", +[](Env&, u32) { return 0u; });
    h.add(X, "sceGxmVertexProgramGetProgram", +[](Env& e, u32 p) { auto it = G.vps.find(p); return it == G.vps.end() ? 0u : it->second.header; });
    h.add(X, "sceGxmFragmentProgramGetProgram", +[](Env& e, u32 p) { auto it = G.fps.find(p); return it == G.fps.end() ? 0u : it->second.header; });

    // Asking about programs
    h.add(X, "sceGxmProgramCheck", +[](Env& e, u32 p) { return p && e.mem.read<u32>(p) == 0x00505847 ? 0u : u32(BAD_VALUE); });
    h.add(X, "sceGxmProgramIsDiscardUsed", +[](Env& e, u32 p) { return e.mem.read<u32>(p + 0x14) >> 3 & 1; }); // (every one of many thousands of shaders agrees with these)
    h.add(X, "sceGxmProgramIsDepthReplaceUsed", +[](Env& e, u32 p) { return e.mem.read<u32>(p + 0x14) >> 4 & 1; });
    h.add(X, "sceGxmProgramGetSize", +[](Env& e, u32 p) { return e.mem.read<u32>(p + 8); });
    h.add(X, "sceGxmProgramGetType", +[](Env& e, u32 p) { return e.mem.read<u32>(p + 0x14) & 1; });
    h.add(X, "sceGxmProgramGetDefaultUniformBufferSize", +[](Env& e, u32 p) { return e.mem.read<u32>(p + 0x64) * 4; });
    h.add(X, "sceGxmProgramGetParameterCount", +[](Env& e, u32 p) { return e.mem.read<u32>(p + 0x24); });
    h.add(X, "sceGxmProgramGetParameter", +[](Env& e, u32 p, u32 i) { return i < e.mem.read<u32>(p + 0x24) ? param_at(e, p, i) : 0u; });
    h.add(X, "sceGxmProgramFindParameterByName", find_param);
    h.add(X, "sceGxmProgramFindParameterBySemantic _sceGxmProgramFindParameterBySemantic", +[](Env& e, u32 prog, u32 what, u32 index) {
        for (u32 i = 0, n = e.mem.read<u32>(prog + 0x24); i < n; i++) if (u32 p = param_at(e, prog, i); e.mem.read<u8>(p + 6) == what && (e.mem.read<u8>(p + 7) & 15) == index) return p;
        return 0u; });
    h.add(X, "sceGxmProgramParameterGetIndex", +[](Env& e, u32 prog, u32 p) { return (p - param_at(e, prog, 0)) / 16; });
    h.add(X, "sceGxmProgramParameterGetCategory", +[](Env& e, u32 p) { return param_flags(e, p) & 15; });
    h.add(X, "sceGxmProgramParameterIsRegFormat", +[](Env& e, u32, u32 p) -> u32 { const u32 t = param_flags(e, p) >> 4 & 15; return t >= 3 && t <= 8; }); // whether it takes the vertices' registers just as they are. (Programs then ask for format 10.)
    h.add(X, "sceGxmProgramParameterGetType", +[](Env& e, u32 p) { return param_flags(e, p) >> 4 & 15; });
    h.add(X, "sceGxmProgramParameterGetComponentCount", +[](Env& e, u32 p) { return param_flags(e, p) >> 8 & 15; });
    h.add(X, "sceGxmProgramParameterGetContainerIndex", +[](Env& e, u32 p) { return param_flags(e, p) >> 12; });
    h.add(X, "sceGxmProgramParameterGetSemantic _sceGxmProgramParameterGetSemantic", +[](Env& e, u32 p) { return u32(e.mem.read<u8>(p + 6)); });
    h.add(X, "sceGxmProgramParameterGetSemanticIndex", +[](Env& e, u32 p) { return u32(e.mem.read<u8>(p + 7)) & 15; });
    h.add(X, "sceGxmProgramParameterGetArraySize", +[](Env& e, u32 p) { return e.mem.read<u32>(p + 8); });
    h.add(X, "sceGxmProgramParameterGetResourceIndex", +[](Env& e, u32 p) { return e.mem.read<u32>(p + 12); });
    h.add(X, "sceGxmProgramParameterGetName", param_name);

    // Surfaces
    h.add(X, "sceGxmColorSurfaceInit", color_init);
    h.add(X, "sceGxmColorSurfaceInitDisabled", +[](Env& e, Ptr<u32> s) { for (u32 i = 0; i < 12; i++) s.write(e, 0, i); return 0u; });
    h.add(X, "sceGxmColorSurfaceIsEnabled", +[](Env& e, Ptr<u32> s) { return s.read(e, 2) & 1; });
    h.add(X, "sceGxmColorSurfaceGetData", +[](Env& e, Ptr<u32> s) { return s.read(e, 5); });
    h.add(X, "sceGxmColorSurfaceSetData", +[](Env& e, Ptr<u32> s, u32 d) { s.write(e, d, 5); return 0u; });
    h.add(X, "sceGxmColorSurfaceGetFormat", +[](Env& e, Ptr<u32> s) { return s.read(e, 1); });
    h.add(X, "sceGxmColorSurfaceSetFormat", +[](Env& e, Ptr<u32> s, u32 f) { s.write(e, f, 1); return 0u; });
    h.add(X, "sceGxmColorSurfaceGetType", +[](Env& e, Ptr<u32> s) { return s.read(e, 2) & ~1u; });
    h.add(X, "sceGxmColorSurfaceGetStrideInPixels", +[](Env& e, Ptr<u32> s) { return s.read(e, 4); });
    h.add(X, "sceGxmColorSurfaceGetScaleMode", +[](Env& e, Ptr<u32> s) { return s ? s.read(e) & ~0x3000u : 0u; });
    h.add(X, "sceGxmColorSurfaceSetScaleMode", +[](Env& e, Ptr<u32> s, u32 m) { if (s) s.write(e, (s.read(e) & 0x3000) | (m & ~0x3000u)); return 0u; });
    h.add(X, "sceGxmColorSurfaceSetClip", +[](Env& e, Ptr<u32> s, u32 x0, u32 y0, u32 x1, u32 y1) { s.write(e, x0 | y0 << 16, 6); s.write(e, x1 | y1 << 16, 7); });
    h.add(X, "sceGxmColorSurfaceSetGammaMode", +[](Env& e, Ptr<u32> s, u32 v) { s.write(e, v); return 0u; });
    h.add(X, "sceGxmColorSurfaceGetGammaMode", +[](Env& e, Ptr<u32> s) { return s.read(e); });
    h.add(X, "sceGxmColorSurfaceSetDitherMode", +[](Env&, u32, u32) { return 0u; });
    h.add(X, "sceGxmDepthStencilSurfaceInit", +[](Env& e, Ptr<u32> s, u32 format, u32 type, u32 stride, u32 d, u32 st) { s.write(e, format | type | 1); s.write(e, d, 1); s.write(e, st, 2); s.write(e, 0x3F800000, 3); s.write(e, stride << 8, 4); return 0u; });
    h.add(X, "sceGxmDepthStencilSurfaceInitDisabled", +[](Env& e, Ptr<u32> s) { for (u32 i = 0; i < 5; i++) s.write(e, 0, i); s.write(e, 0x3F800000, 3); return 0u; });
    h.add(X, "sceGxmDepthStencilSurfaceSetBackgroundDepth", +[](Env& e, Ptr<float> s, float v) { s.write(e, v, 3); });
    h.add(X, "sceGxmDepthStencilSurfaceGetBackgroundDepth", +[](Env& e, Ptr<float> s) { return s.read(e, 3); });
    h.add(X, "sceGxmDepthStencilSurfaceSetBackgroundStencil", +[](Env& e, Ptr<u32> s, u32 v) { s.write(e, (s.read(e, 4) & ~255u) | (v & 255), 4); });
    h.add(X, "sceGxmDepthStencilSurfaceGetBackgroundStencil", +[](Env& e, Ptr<u32> s) { return s.read(e, 4) & 255; });
    h.add(X, "sceGxmDepthStencilSurfaceIsEnabled", +[](Env& e, Ptr<u32> s) { return s.read(e) & 1; });
    h.add(X, "sceGxmDepthStencilSurfaceSetForceLoadMode", +[](Env& e, Ptr<u32> s, u32 on) { s.write(e, (s.read(e) & ~2u) | (on & 2)); });
    h.add(X, "sceGxmDepthStencilSurfaceSetForceStoreMode", +[](Env& e, Ptr<u32> s, u32 on) { s.write(e, (s.read(e) & ~4u) | (on & 4)); });
    h.add(X, "sceGxmDepthStencilSurfaceGetForceLoadMode", +[](Env& e, Ptr<u32> s) { return s.read(e) & 2; });
    h.add(X, "sceGxmDepthStencilSurfaceGetForceStoreMode", +[](Env& e, Ptr<u32> s) { return s.read(e) & 4; });
    h.add(X, "sceGxmDepthStencilSurfaceGetFormat", +[](Env& e, Ptr<u32> s) { return s.read(e) & 0x03EEE000; });
    h.add(X, "sceGxmDepthStencilSurfaceGetStrideInSamples", +[](Env& e, Ptr<u32> s) { return s.read(e, 4) >> 8; });

    // Textures
    using T = gxm::Texture;
    h.add(X, "sceGxmTextureInitSwizzled", texture_init<T::Swizzled>); h.add(X, "sceGxmTextureInitSwizzledArbitrary", texture_init<T::SwizzledArbitrary>);
    h.add(X, "sceGxmTextureInitLinear", texture_init<T::Linear>); h.add(X, "sceGxmTextureInitLinearStrided", texture_init<T::LinearStrided>);
    h.add(X, "sceGxmTextureInitTiled", texture_init<T::Tiled>); h.add(X, "sceGxmTextureInitCube", texture_init<T::Cube>); h.add(X, "sceGxmTextureInitCubeArbitrary", texture_init<T::CubeArbitrary>);
    h.add(X, "sceGxmTextureValidate", +[](Env&, Ptr<u32> p) { return p ? 0u : u32(BAD_TEXTURE); });
    h.add(X, "sceGxmTextureGetType", +[](Env& e, Ptr<u32> p) { return tex(e, p).type() << 29; });
    h.add(X, "sceGxmTextureGetFormat", +[](Env& e, Ptr<u32> p) { return tex(e, p).format(); });
    h.add(X, "sceGxmTextureSetFormat", +[](Env& e, Ptr<u32> p, u32 f) { bits(e, p, 0, 31, 1, f >> 31); bits(e, p, 1, 24, 5, f >> 24); bits(e, p, 3, 28, 3, f >> 12); return 0u; });
    h.add(X, "sceGxmTextureGetWidth", +[](Env& e, Ptr<u32> p) { return tex(e, p).width(); });
    h.add(X, "sceGxmTextureGetHeight", +[](Env& e, Ptr<u32> p) { return tex(e, p).height(); });
    h.add(X, "sceGxmTextureGetData", +[](Env& e, Ptr<u32> p) { return tex(e, p).data(); });
    h.add(X, "sceGxmTextureSetData", +[](Env& e, Ptr<u32> p, u32 d) { p.write(e, (p.read(e, 2) & 3) | (d & ~3u), 2); return 0u; });
    h.add(X, "sceGxmTextureGetPalette", +[](Env& e, Ptr<u32> p) { return tex(e, p).palette(); });
    h.add(X, "sceGxmTextureSetPalette", +[](Env& e, Ptr<u32> p, u32 d) { if (d & 63) return 0x805B001Au; bits(e, p, 3, 0, 26, d >> 6); return 0u; });
    h.add(X, "sceGxmTextureGetStride", +[](Env& e, Ptr<u32> p) { return stride_of(tex(e, p)); });
    h.add(X, "sceGxmTextureGetMipmapCount sceGxmTextureGetMipmapCountUnsafe", +[](Env& e, Ptr<u32> p) { return tex(e, p).mips(); });
    h.add(X, "sceGxmTextureSetMipmapCount", +[](Env& e, Ptr<u32> p, u32 n) { if (!n || n > 13) return u32(BAD_VALUE); bits(e, p, 0, 17, 4, n - 1); return 0u; });
    h.add(X, "sceGxmTextureSetMagFilter", +[](Env& e, Ptr<u32> p, u32 v) { bits(e, p, 0, 12, 2, v); return 0u; });
    h.add(X, "sceGxmTextureGetMagFilter", +[](Env& e, Ptr<u32> p) { return tex(e, p).mag(); });
    h.add(X, "sceGxmTextureSetMinFilter", +[](Env& e, Ptr<u32> p, u32 v) { if (tex(e, p).type() != T::LinearStrided) bits(e, p, 0, 10, 2, v); return 0u; });
    h.add(X, "sceGxmTextureGetMinFilter", +[](Env& e, Ptr<u32> p) { return tex(e, p).min(); });
    h.add(X, "sceGxmTextureSetMipFilter", +[](Env& e, Ptr<u32> p, u32 v) { if (tex(e, p).type() != T::LinearStrided) bits(e, p, 0, 9, 1, v >> 9); return 0u; });
    h.add(X, "sceGxmTextureSetUAddrMode sceGxmTextureSetUAddrModeSafe", +[](Env& e, Ptr<u32> p, u32 v) { return set_mode(e, p, 6, v); });
    h.add(X, "sceGxmTextureGetUAddrMode sceGxmTextureGetUAddrModeSafe", +[](Env& e, Ptr<u32> p) { return tex(e, p).u_mode(); });
    h.add(X, "sceGxmTextureSetVAddrMode sceGxmTextureSetVAddrModeSafe", +[](Env& e, Ptr<u32> p, u32 v) { return set_mode(e, p, 3, v); });
    h.add(X, "sceGxmTextureGetVAddrMode", +[](Env& e, Ptr<u32> p) { return tex(e, p).v_mode(); });
    h.add(X, "sceGxmTextureSetLodBias", +[](Env& e, Ptr<u32> p, u32 v) { if (tex(e, p).type() != T::LinearStrided) bits(e, p, 0, 21, 6, v); return 0u; });
    h.add(X, "sceGxmTextureGetMipFilter", +[](Env& e, Ptr<u32> p) { return tex(e, p).type() == T::LinearStrided ? 0u : p.read(e) & 0x200; });
    h.add(X, "sceGxmTextureGetLodMin", +[](Env&, u32) { return 0u; }); // (none are left out)
    h.add(X, "sceGxmTextureGetLodBias", +[](Env& e, Ptr<u32> p) { return tex(e, p).type() == T::LinearStrided ? 0u : p.read(e) >> 21 & 63; });
    h.add(X, "sceGxmTextureGetGammaMode", +[](Env& e, Ptr<u32> p) { return p.read(e) & 0x18000000; });
    h.add(X, "sceGxmTextureSetGammaMode", +[](Env& e, Ptr<u32> p, u32 v) { bits(e, p, 0, 27, 2, v >> 27); return 0u; });

    // Precomputed state
    h.add(X, "sceGxmGetPrecomputedVertexStateSize sceGxmGetPrecomputedFragmentStateSize", +[](Env& e, u32 program) { auto c = pre_code(e, program); return c ? pre_size(*c) : 0u; });
    h.add(X, "sceGxmGetPrecomputedDrawSize", +[](Env& e, u32 program) { auto v = G.vps.find(program); return v == G.vps.end() ? 0u : std::max(16u, u32(v->second.streams.size()) * 4); });
    h.add(X, "sceGxmPrecomputedVertexStateInit sceGxmPrecomputedFragmentStateInit", pre_state);
    h.add(X, "sceGxmPrecomputedDrawInit", pre_init);
    h.add(X, "sceGxmPrecomputedVertexStateSetDefaultUniformBuffer sceGxmPrecomputedFragmentStateSetDefaultUniformBuffer", +[](Env& e, Ptr<u32> s, u32 b) { s.write(e, b, 1); });
    h.add(X, "sceGxmPrecomputedVertexStateGetDefaultUniformBuffer sceGxmPrecomputedFragmentStateGetDefaultUniformBuffer", +[](Env& e, Ptr<u32> s) { return s.read(e, 1); });
    h.add(X, "sceGxmPrecomputedVertexStateSetTexture sceGxmPrecomputedFragmentStateSetTexture", pre_texture);
    h.add(X, "sceGxmPrecomputedVertexStateSetAllTextures sceGxmPrecomputedFragmentStateSetAllTextures", set_all_textures);
    h.add(X, "sceGxmPrecomputedDrawSetVertexStream", +[](Env& e, Ptr<u32> s, u32 i, u32 p) { auto v = G.vps.find(s.read(e)); if (v == G.vps.end()) return u32(NO_PROGRAM); if (i > 15) return u32(BAD_VALUE); if (i < v->second.streams.size()) e.mem.write<u32>(s.read(e, 2) + i * 4, p); return 0u; });
    h.add(X, "sceGxmPrecomputedDrawSetAllVertexStreams", +[](Env& e, Ptr<u32> s, Ptr<u32> all) { auto v = G.vps.find(s.read(e)); if (v == G.vps.end()) return u32(NO_PROGRAM); for (u32 i = 0; i < v->second.streams.size(); i++) e.mem.write<u32>(s.read(e, 2) + i * 4, all.read(e, i)); return 0u; });
    h.add(X, "sceGxmPrecomputedDrawSetParams", +[](Env& e, Ptr<u32> s, u32 prim, u32 format, u32 idx, u32 n) { s.write(e, prim, 3); s.write(e, format, 4); s.write(e, idx, 5); s.write(e, n, 6); s.write(e, n, 7); });
    h.add(X, "sceGxmPrecomputedDrawSetParamsInstanced", +[](Env& e, Ptr<u32> s, u32 prim, u32 format, u32 idx, u32 n, u32 wrap) { s.write(e, prim, 3); s.write(e, format, 4); s.write(e, idx, 5); s.write(e, n, 6); s.write(e, wrap, 7); });
    h.add(X, "sceGxmPrecomputedVertexStateSetUniformBuffer sceGxmPrecomputedFragmentStateSetUniformBuffer", pre_buffer);
    h.add("f76b66bd", "1625d348", pre_texture); // for a vertex program: it has no public name
    h.add(X, "sceGxmPrecomputedVertexStateSetAllUniformBuffers sceGxmPrecomputedFragmentStateSetAllUniformBuffers", set_all_blocks);
    h.add(X, "sceGxmSetVertexUniformBuffer", +[](Env& e, u32 c, u32 i, u32 p) { if (i >= BLOCKS) return u32(BAD_VALUE); ctx(e, c).vertex_blocks[i] = p; return 0u; });
    h.add(X, "sceGxmSetFragmentUniformBuffer", +[](Env& e, u32 c, u32 i, u32 p) { if (i >= BLOCKS) return u32(BAD_VALUE); ctx(e, c).fragment_blocks[i] = p; return 0u; });
    h.add(X, "sceGxmSetPrecomputedVertexState", +[](Env& e, u32 c, Ptr<u32> s) { take_state(e, ctx(e, c).prepared[0], s); });
    h.add(X, "sceGxmSetPrecomputedFragmentState", +[](Env& e, u32 c, Ptr<u32> s) { take_state(e, ctx(e, c).prepared[1], s); });
    h.add(X, "sceGxmDrawPrecomputed", +[](Env& e, u32 c, Ptr<u32> s) { Context& x = ctx(e, c); u32 keep[16]; std::copy(std::begin(x.streams), std::end(x.streams), keep); auto v = G.vps.find(s.read(e)); if (v == G.vps.end()) return u32(NO_PROGRAM); for (u32 i = 0; i < v->second.streams.size(); i++) x.streams[i] = e.mem.read<u32>(s.read(e, 2) + i * 4);
        u32 n = s.read(e, 6), wrap = std::max(1u, s.read(e, 7)); x.draw_vp = s.read(e); u32 r = do_draw(e, c, s.read(e, 3), s.read(e, 4), s.read(e, 5), std::min(n, wrap), std::max(1u, n / wrap)); x.draw_vp = 0; std::copy(std::begin(keep), std::end(keep), x.streams); return r; });
}
