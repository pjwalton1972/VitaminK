// SPDX-License-Identifier: GPL-3.0-or-later
// The system's half of FIOS2, the file library that games carry with them. Its overlays put one folder in place of, or
// on top of, another, and the library asks here for what a path really means.
#include "hle.h"
#include <cstring>
#define K e.kernel

namespace {
struct Overlay { u8 type, order; std::string dst, src; };
std::map<u32, Overlay>& all(Env& e) { if (!e.overlays) e.overlays = std::make_shared<std::map<u32, Overlay>>(); return *std::static_pointer_cast<std::map<u32, Overlay>>(e.overlays); }
constexpr u32 SIZE = 0x258, DST = 0x10, SRC = 0x10 + 292, NOT_FOUND = 0x80010002;

Overlay take(Env& e, u32 p) {
    Overlay o{e.mem.read<u8>(p), e.mem.read<u8>(p + 1), e.mem.cstr(p + DST, 291), e.mem.cstr(p + SRC, 291)};
    for (auto* s : {&o.dst, &o.src}) while (!s->empty() && s->back() == '/') s->pop_back();
    return o;
}
// The rest of `path` if it's `folder` or inside it.
bool within(const std::string& path, const std::string& folder, std::string& rest) {
    if (path.compare(0, folder.size(), folder)) return false;
    rest = path.substr(folder.size()); if (rest.empty() || folder.empty() || folder.back() == ':') return true;
    return rest[0] == '/';
}
u32 info(Env& e, u32 pid, u32 id, u32 p) {
    auto it = all(e).find(id); if (it == all(e).end()) return NOT_FOUND;
    auto& o = it->second; u8* d = e.mem.host(p, SIZE); std::memset(d, 0, SIZE); d[0] = o.type; d[1] = o.order;
    e.mem.write<u16>(p + 2, u16(o.dst.size())); e.mem.write<u16>(p + 4, u16(o.src.size())); e.mem.write<u32>(p + 8, pid); e.mem.write<u32>(p + 12, id);
    std::memcpy(d + DST, o.dst.data(), o.dst.size()); std::memcpy(d + SRC, o.src.data(), o.src.size()); return 0;
}
u32 resolve(Env& e, bool writing, const std::string& in, u32 out, u32 room, u32 low, u32 high) {
    std::vector<const Overlay*> list; for (auto& [id, o] : all(e)) if (o.order >= low && o.order <= high) list.push_back(&o);
    std::stable_sort(list.begin(), list.end(), [](auto* a, auto* b) { return a->order < b->order; });
    std::string path = in, rest;
    for (auto* o : list) {
        if (!within(path, o->dst, rest)) continue;
        if (o->src.size() && o->src.back() == ':' && rest.size() && rest[0] == '/') rest.erase(0, 1);
        std::string other = o->src + rest; FileInfo a, b; bool use = o->type == 0 || (o->type == 3 && writing);
        if (!use && !e.vfs.stat(other, a)) use = o->type != 2 || e.vfs.stat(path, b) || a.mtime > b.mtime;
        if (use) path = other;
    }
    if (path.size() + 1 > room) return 0x80010016;
    std::memcpy(e.mem.host(out, u32(path.size() + 1)), path.c_str(), path.size() + 1); return 0;
}
}

void register_fios(Hle& h) {
    const char *U = "SceFios2User", *V = "SceFios2Kernel";  // V is what the first version of the library asks: the same things, but with whatever doesn't fit in four words in a block
    auto both = [&](const std::string& what, auto fn) { h.add(U, ("sceFiosOverlay" + what + "02").c_str(), fn); h.add(V, ("_sceFiosKernelOverlay" + what).c_str(), fn); };
    both("AddForProcess", +[](Env& e, u32, u32 p, Ptr<u32> id) { u32 n = K.new_uid(); all(e)[n] = take(e, p); if (id) id.write(e, n); return 0u; });
    both("ModifyForProcess", +[](Env& e, u32, u32 id, u32 p) -> u32 { if (!all(e).count(id)) return NOT_FOUND; all(e)[id] = take(e, p); return 0; });
    both("RemoveForProcess", +[](Env& e, u32, u32 id) { return all(e).erase(id) ? 0u : NOT_FOUND; });
    both("GetInfoForProcess", info);
    h.add(V, "_sceFiosKernelOverlayAdd", +[](Env& e, u32 p, Ptr<u32> id) { u32 n = K.new_uid(); all(e)[n] = take(e, p); if (id) id.write(e, n); return 0u; });
    h.add(V, "_sceFiosKernelOverlayModify", +[](Env& e, u32 id, u32 p) -> u32 { if (!all(e).count(id)) return NOT_FOUND; all(e)[id] = take(e, p); return 0; });
    h.add(V, "_sceFiosKernelOverlayRemove", +[](Env& e, u32 id) { return all(e).erase(id) ? 0u : NOT_FOUND; });
    h.add(V, "_sceFiosKernelOverlayGetInfo", +[](Env& e, u32 id, u32 p) { return info(e, 0, id, p); });
    // Folders seen through the overlays: a Vita says itself that these aren't done.
    h.add(V, "_sceFiosKernelOverlayDHOpenSync _sceFiosKernelOverlayDHCloseSync _sceFiosKernelOverlayDHReadSync _sceFiosKernelOverlayDHStatSync _sceFiosKernelOverlayDHSyncSync _sceFiosKernelOverlayDHChstatSync", +[](Env&, u32) { return 0x8001005Fu; });
    h.add(U, "sceFiosOverlayGetList02", +[](Env& e, u32, u32 low, u32 high, Ptr<u32> ids, u32 room, Ptr<u32> n) {
        u32 k = 0; for (auto& [id, o] : all(e)) if (o.order >= (low & 255) && o.order <= (high & 255)) { if (ids && k < room) ids.write(e, id, k); k++; }
        if (n) n.write(e, k);
        return 0u; });
    h.add(U, "sceFiosOverlayResolveSync02", +[](Env& e, u32, u32 writing, Str in, u32 out, u32 room) { return resolve(e, writing, in.get(e), out, room, 0, 255); });
    h.add(U, "sceFiosOverlayResolveWithRangeSync02", +[](Env& e, u32, u32 writing, Str in, u32 out, u32 room, u32 low, u32 high) { return resolve(e, writing, in.get(e), out, room, low & 255, high & 255); });
    both("GetRecommendedScheduler", +[](Env&, u32, u32, u32) { return 0u; });
    both("ThreadIsDisabled", +[](Env& e) { return u32(K.current->overlays_off); });
    both("ThreadSetDisabled", +[](Env& e, u32 off) { K.current->overlays_off = off != 0; return 0u; });
    h.add(V, "_sceFiosKernelOverlayGetList", +[](Env& e, u32, u32 low, u32 high, Ptr<u32> o) {
        const Ptr<u32> ids{o.read(e)}, n{o.read(e, 2)}; const u32 room = o.read(e, 1); u32 k = 0;
        for (auto& [id, v] : all(e)) if (v.order >= (low & 255) && v.order <= (high & 255)) { if (ids && k < room) ids.write(e, id, k); k++; }
        if (n) n.write(e, k);
        return 0u; });
    h.add(V, "_sceFiosKernelOverlayResolveSync", +[](Env& e, u32, u32 writing, Str in, Ptr<u32> o) { return resolve(e, writing, in.get(e), o.read(e), o.read(e, 1), 0, 255); });
    h.add(V, "_sceFiosKernelOverlayResolveWithRangeSync", +[](Env& e, u32, u32 writing, Str in, Ptr<u32> o) { const u32 r = o.read(e, 2); return resolve(e, writing, in.get(e), o.read(e), o.read(e, 1), r & 255, r >> 8 & 255); });
}
