// SPDX-License-Identifier: GPL-3.0-or-later
// SceNet, on the host's own sockets. They never block here: a program that
// waits has its thread parked, and the socket is looked at again shortly.
#include "hle.h"
#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <mutex>
#include <thread>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#define K e.kernel

// The Vita's numbers are BSD's.
static u32 bsd(int e) {
    switch (e) {
    case EPERM: return 1; case ENOENT: return 2; case EINTR: return 4; case EIO: return 5; case EBADF: return 9; case ENOMEM: return 12; case EACCES: return 13; case EFAULT: return 14; case EINVAL: return 22; case EMFILE: return 24; case EPIPE: return 32;
    case EAGAIN: return 35; case EINPROGRESS: return 36; case EALREADY: return 37; case ENOTSOCK: return 38; case EDESTADDRREQ: return 39; case EMSGSIZE: return 40; case EPROTOTYPE: return 41; case ENOPROTOOPT: return 42; case EPROTONOSUPPORT: return 43; case EOPNOTSUPP: return 45;
    case EAFNOSUPPORT: return 47; case EADDRINUSE: return 48; case EADDRNOTAVAIL: return 49; case ENETDOWN: return 50; case ENETUNREACH: return 51; case ECONNABORTED: return 53; case ECONNRESET: return 54; case ENOBUFS: return 55; case EISCONN: return 56; case ENOTCONN: return 57;
    case ETIMEDOUT: return 60; case ECONNREFUSED: return 61; case EHOSTDOWN: return 64; case EHOSTUNREACH: return 65; default: return 5;
    }
}
struct Socket { int fd = -1; bool nonblock = false; u32 receive_us = 0, send_us = 0, aborts = 0; ~Socket() { if (fd >= 0) ::close(fd); } };
struct Epoll { struct Item { u32 events; u64 data; }; std::map<u32, Item> items; };
struct Net {
    bool on = false; u32 next = 1; std::map<u32, std::shared_ptr<Socket>> sockets; std::map<u32, Epoll> epolls; std::map<u32, u32> resolvers; u32 last_error = 0, error_at = 0;
    u32 id() { return next++; }
};
static Net& N(Env& e) { if (!e.net) e.net = std::make_shared<Net>(); return *static_cast<Net*>(e.net.get()); }
static u32 fail(Env& e, u32 n) { N(e).last_error = n; if (N(e).error_at) e.mem.write<u32>(N(e).error_at, n); return 0x80410100 | n; }
static u32 failed(Env& e) { return fail(e, bsd(errno)); }
static std::shared_ptr<Socket> sock(Env& e, u32 s) { auto it = N(e).sockets.find(s); return it == N(e).sockets.end() ? nullptr : it->second; }
#define SOCKET(v, s) auto v = sock(e, s); if (!v) return fail(e, 9)

static bool get_addr(Env& e, u32 p, u32 n, sockaddr_in& a) { // length, family, port, address
    if (!p || n < 8) return false;
    a = {}; a.sin_family = AF_INET; std::memcpy(&a.sin_port, e.mem.host(p + 2, 2), 2); std::memcpy(&a.sin_addr, e.mem.host(p + 4, 4), 4); return true;
}
static void put_addr(Env& e, u32 p, Ptr<u32> n, const sockaddr_in& a) {
    if (!p) return;
    u8 b[16]{16, 2}; std::memcpy(b + 2, &a.sin_port, 2); std::memcpy(b + 4, &a.sin_addr, 4); u32 have = n ? std::min(n.read(e), 16u) : 16; std::memcpy(e.mem.host(p, have), b, have); if (n) n.write(e, 16);
}
static bool ready(int fd, short what) { pollfd p{fd, what, 0}; return ::poll(&p, 1, 0) > 0; }
// Does `go` at once if it can; otherwise parks the thread and tries again until it can, or the time's up.
template <class F> static u32 when_ready(Env& e, const std::shared_ptr<Socket>& s, short what, u32 limit_us, bool wait, F go) {
    if (!wait || s->nonblock || ready(s->fd, what)) { u32 r = go(); if (r != 0x80410123 || s->nonblock || !wait) return r; }
    u64 end = limit_us ? K.now() + limit_us : Kernel::FOREVER;
    K.poll_every(1000, [&e, s, what, end, go, aborts = s->aborts](u32& r) {
        if (s->aborts != aborts) { r = fail(e, 4); return true; } // another thread has called it off
        if (ready(s->fd, what)) { r = go(); if (r != 0x80410123) return true; }
        if (K.now() < end) return false;
        r = fail(e, 35); return true; });
    return 0;
}
static u32 new_socket(Env& e, Str, u32 domain, u32 type, u32 proto) {
    if (domain != 2) return fail(e, 47);
    if (type != 1 && type != 2) return fail(e, type >= 6 ? 43 : 1); // (no raw sockets, nor Sony's peer-to-peer ones)
    int fd = ::socket(AF_INET, type == 1 ? SOCK_STREAM : SOCK_DGRAM, proto == 6 || proto == 17 ? int(proto) : 0); if (fd < 0) return failed(e);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    auto s = std::make_shared<Socket>(); s->fd = fd; u32 id = N(e).id(); N(e).sockets[id] = s; return id;
}
static u32 connect_to(Env& e, u32 id, u32 p, u32 n) {
    SOCKET(s, id); sockaddr_in a; if (!get_addr(e, p, n, a)) return fail(e, 22);
    if (!::connect(s->fd, reinterpret_cast<sockaddr*>(&a), sizeof a)) return 0;
    if (errno != EINPROGRESS || s->nonblock) return failed(e);
    K.poll_every(1000, [&e, s](u32& r) { if (!ready(s->fd, POLLOUT)) return false; int err = 0; socklen_t l = sizeof err; getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &err, &l); r = err ? fail(e, bsd(err)) : 0; return true; });
    return 0;
}
static u32 accept_one(Env& e, u32 id, u32 p, Ptr<u32> n) {
    SOCKET(s, id);
    return when_ready(e, s, POLLIN, s->receive_us, true, [&e, s, p, n]() -> u32 {
        sockaddr_in a{}; socklen_t l = sizeof a; int fd = ::accept(s->fd, reinterpret_cast<sockaddr*>(&a), &l); if (fd < 0) return failed(e);
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK); put_addr(e, p, n, a);
        auto t = std::make_shared<Socket>(); t->fd = fd; u32 i = N(e).id(); N(e).sockets[i] = t; return i; });
}
static u32 receive(Env& e, u32 id, u32 buf, u32 len, u32 flags, u32 from, Ptr<u32> from_n) {
    SOCKET(s, id); if (len) e.mem.host(buf, len);
    int f = (flags & 1 ? MSG_OOB : 0) | (flags & 2 ? MSG_PEEK : 0);
    if (!len) return 0;
    if (flags & 0x40 && !s->nonblock) { // all of it
        auto got = std::make_shared<u32>(0);
        return when_ready(e, s, POLLIN, s->receive_us, true, [&e, s, buf, len, got]() -> u32 { ssize_t r = ::recv(s->fd, e.mem.host(buf + *got, len - *got), len - *got, 0); if (r < 0) return failed(e); *got += u32(r); return !r || *got == len ? *got : 0x80410123; });
    }
    return when_ready(e, s, POLLIN, s->receive_us, !(flags & 0x80), [&e, s, buf, len, f, from, from_n]() -> u32 {
        sockaddr_in a{}; socklen_t l = sizeof a; ssize_t r = ::recvfrom(s->fd, e.mem.host(buf, len), len, f, reinterpret_cast<sockaddr*>(&a), &l); if (r < 0) return failed(e);
        if (l && a.sin_family == AF_INET) put_addr(e, from, from_n, a);
        return u32(r); });
}
static u32 send_to(Env& e, u32 id, u32 buf, u32 len, u32 flags, u32 to, u32 to_n) {
    SOCKET(s, id); if (len) e.mem.host(buf, len);
    sockaddr_in a; bool named = get_addr(e, to, to_n, a); auto sent = std::make_shared<u32>(0); static u8 nothing;
    return when_ready(e, s, POLLOUT, s->send_us, !(flags & 0x80), [&e, s, buf, len, flags, named, a, sent]() -> u32 {
        const void* d = len ? static_cast<const void*>(e.mem.host(buf + *sent, len - *sent)) : &nothing;
        ssize_t r = ::sendto(s->fd, d, len - *sent, MSG_NOSIGNAL | (flags & 1 ? MSG_OOB : 0), named ? reinterpret_cast<const sockaddr*>(&a) : nullptr, named ? sizeof a : 0);
        if (r < 0) return *sent && errno == EAGAIN && s->nonblock ? *sent : failed(e);
        *sent += u32(r); return *sent >= len || s->nonblock || flags & 0x80 ? *sent : 0x80410123; });
}
static u32 msg(Env& e, u32 id, u32 p, u32 flags, bool sending) { // one buffer after another; name, name length, parts, how many
    SOCKET(s, id); u32 name = e.mem.read<u32>(p), name_n = e.mem.read<u32>(p + 4), v = e.mem.read<u32>(p + 8), n = e.mem.read<u32>(p + 12); if (n > 64) return fail(e, 40);
    auto parts = std::make_shared<std::vector<iovec>>(); for (u32 i = 0; i < n; i++) if (u32 l = e.mem.read<u32>(v + i * 8 + 4)) parts->push_back({e.mem.host(e.mem.read<u32>(v + i * 8), l), l});
    return when_ready(e, s, sending ? POLLOUT : POLLIN, sending ? s->send_us : s->receive_us, !(flags & 0x80), [&e, s, p, name, name_n, parts, sending]() -> u32 {
        sockaddr_in a{}; msghdr m{}; m.msg_iov = parts->data(); m.msg_iovlen = decltype(m.msg_iovlen)(parts->size());
        if (sending) { if (get_addr(e, name, name_n, a)) { m.msg_name = &a; m.msg_namelen = sizeof a; } } else { m.msg_name = &a; m.msg_namelen = sizeof a; }
        ssize_t r = sending ? ::sendmsg(s->fd, &m, MSG_NOSIGNAL) : ::recvmsg(s->fd, &m, 0); if (r < 0) return failed(e);
        if (!sending) { if (name && m.msg_namelen) put_addr(e, name, {p + 4}, a); e.mem.write<u32>(p + 20, 0); e.mem.write<u32>(p + 24, m.msg_flags & MSG_TRUNC ? 0x10 : 0); }
        return u32(r); });
}
static bool option(u32 level, u32 name, int& l, int& n) {
    if (level == 0xFFFF) { l = SOL_SOCKET; switch (name) { case 4: n = SO_REUSEADDR; return true; case 8: n = SO_KEEPALIVE; return true; case 0x20: n = SO_BROADCAST; return true; case 0x200: n = SO_REUSEPORT; return true; case 0x1001: n = SO_SNDBUF; return true; case 0x1002: n = SO_RCVBUF; return true; case 0x1007: n = SO_ERROR; return true; case 0x1008: n = SO_TYPE; return true; default: return false; } }
    if (level == 6) { l = IPPROTO_TCP; if (name == 1) { n = TCP_NODELAY; return true; } if (name == 2) { n = TCP_MAXSEG; return true; } return false; }
    if (level == 0) { l = IPPROTO_IP; switch (name) { case 3: n = IP_TOS; return true; case 4: n = IP_TTL; return true; case 9: n = IP_MULTICAST_IF; return true; case 10: n = IP_MULTICAST_TTL; return true; case 11: n = IP_MULTICAST_LOOP; return true; case 12: n = IP_ADD_MEMBERSHIP; return true; case 13: n = IP_DROP_MEMBERSHIP; return true; default: return false; } }
    return false;
}
static u32 set_option(Env& e, u32 id, u32 level, u32 name, Ptr<u32> p, u32 n) {
    SOCKET(s, id); if (!p || !n) return fail(e, 22);
    u32 v = n >= 4 ? p.read(e) : e.mem.read<u8>(p.addr);
    if (level == 0xFFFF) { if (name == 0x1100) { s->nonblock = v; return 0; } if (name == 0x1006) { s->receive_us = v; return 0; } if (name == 0x1005) { s->send_us = v; return 0; }
        if (name == 0x80 && n >= 8) { linger l{int(v), int(p.read(e, 1))}; return setsockopt(s->fd, SOL_SOCKET, SO_LINGER, &l, sizeof l) ? failed(e) : 0; } }
    int l, o; if (!option(level, name, l, o)) return level == 0xFFFF ? 0 : fail(e, 42);
    return setsockopt(s->fd, l, o, e.mem.host(p.addr, n), n) ? failed(e) : 0;
}
static u32 get_option(Env& e, u32 id, u32 level, u32 name, Ptr<u32> p, Ptr<u32> n) {
    SOCKET(s, id); if (!p || !n || n.read(e) < 4) return fail(e, 22);
    u32 v = 0;
    if (level == 0xFFFF && name == 0x1100) v = s->nonblock; else if (level == 0xFFFF && name == 0x1006) v = s->receive_us; else if (level == 0xFFFF && name == 0x1005) v = s->send_us;
    else { int l, o, x = 0; socklen_t z = sizeof x; if (!option(level, name, l, o)) return fail(e, 42); if (getsockopt(s->fd, l, o, &x, &z)) return failed(e); v = level == 0xFFFF && name == 0x1007 && x ? bsd(x) : u32(x); }
    p.write(e, v); n.write(e, 4); return 0;
}
static u32 name_of(Env& e, u32 id, u32 p, Ptr<u32> n, bool peer) { SOCKET(s, id); sockaddr_in a{}; socklen_t l = sizeof a; if (peer ? getpeername(s->fd, reinterpret_cast<sockaddr*>(&a), &l) : getsockname(s->fd, reinterpret_cast<sockaddr*>(&a), &l)) return failed(e); put_addr(e, p, n, a); return 0; }

static u32 epoll_control(Env& e, u32 id, u32 op, u32 s, u32 ev) {
    auto it = N(e).epolls.find(id); if (it == N(e).epolls.end()) return fail(e, 9);
    if (op == 3) { it->second.items.erase(s); return 0; }
    if (!ev || !sock(e, s)) return fail(e, 9);
    it->second.items[s] = {e.mem.read<u32>(ev), e.mem.read<u64>(ev + 24)}; return 0;
}
static u32 epoll_look(Env& e, u32 id, u32 out, u32 max) {
    auto it = N(e).epolls.find(id); if (it == N(e).epolls.end()) return 0;
    std::vector<pollfd> p; std::vector<Epoll::Item> items; std::vector<u32> ids;
    for (auto& [s, i] : it->second.items) if (auto k = sock(e, s)) { p.push_back({k->fd, short((i.events & 1 ? POLLIN : 0) | (i.events & 2 ? POLLOUT : 0)), 0}); items.push_back(i); ids.push_back(s); }
    if (p.empty() || ::poll(p.data(), nfds_t(p.size()), 0) <= 0) return 0;
    u32 n = 0;
    for (size_t i = 0; i < p.size() && n < max; i++) {
        u32 r = (p[i].revents & POLLIN ? 1u : 0) | (p[i].revents & POLLOUT ? 2u : 0) | (p[i].revents & POLLERR ? 8u : 0) | (p[i].revents & POLLHUP ? 16u : 0); r &= items[i].events | 24; if (!r) continue;
        u32 q = out + n++ * 32; std::memset(e.mem.host(q, 32), 0, 32); e.mem.write<u32>(q, r); e.mem.write<u32>(q + 8, ids[i]); e.mem.write<u64>(q + 24, items[i].data);
    }
    return n;
}
static u32 epoll_wait(Env& e, u32 id, u32 out, u32 max, i32 us) {
    if (!N(e).epolls.count(id)) return fail(e, 9);
    if (u32 n = epoll_look(e, id, out, max); n || !us) return n;
    u64 end = us < 0 ? Kernel::FOREVER : K.now() + u32(us);
    K.poll_every(us > 0 && us < 1000 ? u64(us) : 1000, [&e, id, out, max, end](u32& r) { r = epoll_look(e, id, out, max); return r || K.now() >= end; });
    return 0;
}
static u32 look_up(Env& e, u32 id, Str host, u32 out, u32 timeout, u32, u32) {
    if (!N(e).resolvers.count(id)) return fail(e, 9);
    std::string h = host.get(e); in_addr a; if (inet_pton(AF_INET, h.c_str(), &a) == 1) { std::memcpy(e.mem.host(out, 4), &a, 4); return 0; }
    // On a thread of its own, which may outlast our interest in the answer.
    struct Answer { std::mutex m; bool done = false, ok = false; in_addr a{}; }; auto w = std::make_shared<Answer>();
    std::thread([w, h] { addrinfo hint{}, *r = nullptr; hint.ai_family = AF_INET; int x = getaddrinfo(h.c_str(), nullptr, &hint, &r); std::lock_guard g(w->m); if (!x && r) { w->ok = true; w->a = reinterpret_cast<sockaddr_in*>(r->ai_addr)->sin_addr; } if (r) freeaddrinfo(r); w->done = true; }).detach();
    u64 end = K.now() + (timeout ? timeout : 10000000);
    K.poll_every(2000, [&e, w, out, end](u32& r) { std::lock_guard g(w->m); if (!w->done && K.now() < end) return false; if (w->ok) std::memcpy(e.mem.host(out, 4), &w->a, 4); r = w->ok ? 0 : w->done ? 0x804101E4 : 0x804101E0; return true; });
    return 0;
}
// The other way round: whose address is this?
static u32 whose(Env& e, u32 id, u32 addr, u32 out, u32 room, u32 timeout, u32) {
    if (!N(e).resolvers.count(id)) return fail(e, 9);
    if (!addr || !out || !room) return fail(e, 22);
    sockaddr_in a{}; a.sin_family = AF_INET; std::memcpy(&a.sin_addr, e.mem.host(addr, 4), 4);
    struct Answer { std::mutex m; bool done = false; std::string name; }; auto w = std::make_shared<Answer>();
    std::thread([w, a] { char b[256]{}; int x = getnameinfo(reinterpret_cast<const sockaddr*>(&a), sizeof a, b, sizeof b, nullptr, 0, NI_NAMEREQD); std::lock_guard g(w->m); if (!x) w->name = b; w->done = true; }).detach();
    u64 end = K.now() + (timeout ? timeout : 10000000);
    K.poll_every(2000, [&e, w, out, room, end](u32& r) {
        std::lock_guard g(w->m); if (!w->done && K.now() < end) return false;
        const bool fits = w->name.size() < room; if (!w->name.empty() && fits) std::memcpy(e.mem.host(out, u32(w->name.size()) + 1), w->name.c_str(), w->name.size() + 1);
        r = !w->done ? 0x804101E0 : w->name.empty() ? 0x804101E4 : fits ? 0 : fail(e, 28); return true; });
    return 0;
}
static bool own_address(in_addr& a, in_addr& mask) {
    ifaddrs* all = nullptr; bool ok = false; if (getifaddrs(&all)) return false;
    for (auto* i = all; i; i = i->ifa_next) if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && i->ifa_flags & IFF_UP && !(i->ifa_flags & IFF_LOOPBACK)) {
        if (ok && std::string(i->ifa_name).rfind("wlan", 0)) continue; // Wi-Fi if there is any
        a = reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr; if (i->ifa_netmask) mask = reinterpret_cast<sockaddr_in*>(i->ifa_netmask)->sin_addr; ok = true; }
    freeifaddrs(all); return ok;
}
static u32 net_info(Env& e, u32 code, u32 p) {
    if (!p) return 0x80412102;
    in_addr a{}, m{}; bool up = own_address(a, m); auto text = [&](const std::string& s) { std::memcpy(e.mem.host(p, u32(s.size()) + 1), s.c_str(), s.size() + 1); return 0u; };
    auto ip = [&](in_addr x) { char b[32]; return std::string(inet_ntop(AF_INET, &x, b, sizeof b)); };
    if (!up && code >= 14) return 0x80412108;       // not connected
    switch (code) {
    case 1: return text("VitaminK"); case 2: e.mem.write<u32>(p, 0); return 0; case 3: case 6: { const u8 mac[6] = {0x02, 0x56, 0x4B, 0, 0, 1}; std::memcpy(e.mem.host(p, 6), mac, 6); return 0; }
    case 4: e.mem.write<u32>(p, 1500); return 0; case 5: e.mem.write<u32>(p, up); return 0; case 7: return text("Wi-Fi"); case 8: e.mem.write<u32>(p, 3); return 0; case 9: e.mem.write<u32>(p, 50); return 0; case 10: e.mem.write<u32>(p, 100); return 0; case 11: e.mem.write<u32>(p, 1); return 0; case 12: e.mem.write<u32>(p, 0); return 0;
    case 13: return text("vitamink"); case 15: return text(ip(a)); case 16: return text(ip(m)); case 17: { in_addr g; g.s_addr = (a.s_addr & m.s_addr) | htonl(1); return text(ip(g)); } case 18: return text("1.1.1.1"); case 19: return text("0.0.0.0"); case 20: e.mem.write<u32>(p, 0); return 0;
    default: return 0x80412102;
    }
}

void register_net(Hle& h) {
    const char *S = "SceNet", *C = "SceNetCtl";
    h.add(S, "sceNetInit", +[](Env& e, u32 p) -> u32 { if (!p) return fail(e, 22); if (N(e).on) return fail(e, 17); N(e).on = true; return 0; });
    h.add(S, "sceNetTerm", +[](Env& e) { u32 at = N(e).error_at; e.net.reset(); N(e).error_at = at; return 0u; });
    h.add(S, "sceNetErrnoLoc", +[](Env& e) { Net& n = N(e); if (!n.error_at) { n.error_at = e.mem.allocate(0x1000, "network errors", Memory::PHYCONT); e.mem.write<u32>(n.error_at, n.last_error); } return n.error_at; });
    h.add(S, "sceNetSocket", new_socket); h.add(S, "sceNetConnect", connect_to); h.add(S, "sceNetAccept", accept_one);
    h.add(S, "sceNetSocketClose", +[](Env& e, u32 s) { return N(e).sockets.erase(s) ? 0u : fail(e, 9); });
    h.add(S, "sceNetBind", +[](Env& e, u32 id, u32 p, u32 n) -> u32 { SOCKET(s, id); sockaddr_in a; if (!get_addr(e, p, n, a)) return fail(e, 22); return ::bind(s->fd, reinterpret_cast<sockaddr*>(&a), sizeof a) ? failed(e) : 0; });
    h.add(S, "sceNetListen", +[](Env& e, u32 id, u32 n) -> u32 { SOCKET(s, id); return ::listen(s->fd, int(n)) ? failed(e) : 0; });
    h.add(S, "sceNetSocketAbort", +[](Env& e, u32 id, u32) -> u32 { SOCKET(s, id); s->aborts++; return 0; });
    h.add(S, "sceNetShutdown", +[](Env& e, u32 id, u32 how) -> u32 { SOCKET(s, id); return ::shutdown(s->fd, int(how)) ? failed(e) : 0; });
    h.add(S, "sceNetRecv", +[](Env& e, u32 s, u32 b, u32 n, u32 f) { return receive(e, s, b, n, f, 0, {}); }); h.add(S, "sceNetRecvfrom", receive);
    h.add(S, "sceNetSend", +[](Env& e, u32 s, u32 b, u32 n, u32 f) { return send_to(e, s, b, n, f, 0, 0); }); h.add(S, "sceNetSendto", send_to);
    h.add(S, "sceNetSendmsg", +[](Env& e, u32 s, u32 m, u32 f) { return msg(e, s, m, f, true); }); h.add(S, "sceNetRecvmsg", +[](Env& e, u32 s, u32 m, u32 f) { return msg(e, s, m, f, false); });
    h.add(S, "sceNetSetsockopt", set_option); h.add(S, "sceNetGetsockopt", get_option);
    h.add(S, "sceNetGetsockname", +[](Env& e, u32 s, u32 p, Ptr<u32> n) { return name_of(e, s, p, n, false); }); h.add(S, "sceNetGetpeername", +[](Env& e, u32 s, u32 p, Ptr<u32> n) { return name_of(e, s, p, n, true); });
    h.add(S, "sceNetEpollCreate", +[](Env& e, u32, u32) { u32 i = N(e).id(); N(e).epolls[i]; return i; }); h.add(S, "sceNetEpollDestroy", +[](Env& e, u32 i) { return N(e).epolls.erase(i) ? 0u : fail(e, 9); });
    h.add(S, "sceNetEpollControl", epoll_control); h.add(S, "sceNetEpollWait sceNetEpollWaitCB", epoll_wait);
    h.add(S, "sceNetResolverCreate", +[](Env& e, u32, u32, u32) { u32 i = N(e).id(); N(e).resolvers[i] = 1; return i; }); h.add(S, "sceNetResolverDestroy", +[](Env& e, u32 i) { return N(e).resolvers.erase(i) ? 0u : fail(e, 9); });
    h.add(S, "sceNetResolverStartNtoa", look_up); h.add(S, "sceNetResolverStartAton", whose);
    h.add(S, "sceNetInetPton", +[](Env& e, u32 af, Str s, u32 out) -> u32 { in_addr a; if (af != 2) return fail(e, 47); if (inet_pton(AF_INET, s.get(e).c_str(), &a) != 1) return 0; std::memcpy(e.mem.host(out, 4), &a, 4); return 1; });
    h.add(S, "sceNetInetNtop", +[](Env& e, u32 af, u32 p, u32 out, u32 n) -> u32 { char b[32]; if (af != 2) return 0; inet_ntop(AF_INET, e.mem.host(p, 4), b, sizeof b); if (std::strlen(b) + 1 > n) return 0; std::memcpy(e.mem.host(out, n), b, std::strlen(b) + 1); return out; });
    h.add(S, "sceNetHtonl sceNetNtohl", +[](Env&, u32 v) { return u32(htonl(v)); }); h.add(S, "sceNetHtons sceNetNtohs", +[](Env&, u32 v) { return u32(htons(u16(v))); });
    h.add(S, "sceNetGetMacAddress", +[](Env& e, u32 p, u32) { return net_info(e, 3, p); });
    h.add(C, "sceNetCtlInit sceNetCtlCheckCallback", +[](Env&) { return 0u; }); h.add(C, "sceNetCtlTerm", +[](Env&) {});
    h.add(C, "sceNetCtlInetGetInfo", net_info); h.add(C, "sceNetCtlInetGetState", +[](Env& e, Ptr<u32> p) { in_addr a, m; p.write(e, own_address(a, m) ? 3 : 0); return 0u; });
    h.add(C, "sceNetCtlInetRegisterCallback", +[](Env& e, u32, u32, Ptr<u32> id) { if (id) id.write(e, 1); return 0u; }); h.add(C, "sceNetCtlInetUnregisterCallback", +[](Env&, u32) { return 0u; });
}
