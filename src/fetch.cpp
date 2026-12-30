// SPDX-License-Identifier: GPL-3.0-or-later
#include "fetch.h"
#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
namespace fs = std::filesystem;

namespace {
struct Stop {};
struct Lost : Error { using Error::Error; }; // the connection went: worth trying again
constexpr int WAIT = 20000;

struct Line { // one connection
    int fd = -1; std::string kept; const Adding* a = nullptr;
    ~Line() { shut(); }
    void shut() { if (fd >= 0) ::close(fd); fd = -1; kept.clear(); }
    void ready(short what, int ms = WAIT) {
        for (int waited = 0;; waited += 200) {
            if (a && a->stop) throw Stop{};
            pollfd p{fd, what, 0}; int n = ::poll(&p, 1, 200); if (n > 0) return;
            if ((n < 0 && errno != EINTR) || waited >= ms) throw Lost("the Vita stopped answering. It may have gone to sleep, or its FTP screen may be closed");
        }
    }
    void open(const sockaddr_in& to) {
        shut(); fd = ::socket(AF_INET, SOCK_STREAM, 0); if (fd < 0) throw Lost("the network can't be used");
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK); fcntl(fd, F_SETFD, FD_CLOEXEC);
        const char* none = "there's no answer from the Vita. Check the address, that both are on the same Wi-Fi, and that its FTP screen is open";
        if (::connect(fd, reinterpret_cast<const sockaddr*>(&to), sizeof to) && errno != EINPROGRESS) throw Lost(none);
        try { ready(POLLOUT, 6000); } catch (const Lost&) { throw Lost(none); }
        int bad = 0; socklen_t n = sizeof bad; getsockopt(fd, SOL_SOCKET, SO_ERROR, &bad, &n); if (bad) throw Lost(none);
    }
    size_t read(void* to, size_t n) { // 0 at the end
        for (;;) { ready(POLLIN); ssize_t k = ::recv(fd, to, n, 0); if (k >= 0) return size_t(k); if (errno != EAGAIN && errno != EINTR) throw Lost("the connection to the Vita was lost"); }
    }
    void write(const std::string& s) {
        for (size_t at = 0; at < s.size();) { ready(POLLOUT); ssize_t k = ::send(fd, s.data() + at, s.size() - at, MSG_NOSIGNAL); if (k > 0) at += size_t(k); else if (errno != EAGAIN && errno != EINTR) throw Lost("the connection to the Vita was lost"); }
    }
    std::string line() {
        for (;;) {
            if (size_t i = kept.find('\n'); i != kept.npos) { std::string s = kept.substr(0, i); kept.erase(0, i + 1); if (!s.empty() && s.back() == '\r') s.pop_back(); return s; }
            char b[1024]; size_t n = read(b, sizeof b); if (!n || kept.size() > 65536) throw Lost("the connection to the Vita was lost"); kept.append(b, n);
        }
    }
};

class Ftp {
public:
    Ftp(const std::string& address, const Adding* a) {
        std::string s = address; for (const char* x : {"ftp://"}) if (!s.compare(0, std::strlen(x), x)) s.erase(0, std::strlen(x));
        std::erase_if(s, [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }); while (!s.empty() && s.back() == '/') s.pop_back();
        int port = 1337; if (size_t i = s.find(':'); i != s.npos) { port = std::atoi(s.c_str() + i + 1); s.resize(i); }
        if (s.empty() || port < 1 || port > 65535) throw Error("that isn't an address. The Vita shows it on its FTP screen, such as 192.168.1.25:1337");
        addrinfo want{}, *got = nullptr; want.ai_family = AF_INET; want.ai_socktype = SOCK_STREAM;
        if (::getaddrinfo(s.c_str(), nullptr, &want, &got) || !got) throw Error("that isn't an address that can be found. The Vita shows it on its FTP screen, such as 192.168.1.25:1337");
        std::memcpy(&to_, got->ai_addr, sizeof to_); ::freeaddrinfo(got); to_.sin_port = htons(u16(port)); talk_.a = data_.a = a;
    }
    void connect() {
        data_.shut(); talk_.open(to_); int n = answer(); if (n != 220) throw Error("something answered at that address, but it isn't the Vita's FTP");
        n = ask("USER anonymous"); if (n == 331) n = ask("PASS vitamink"); if (n >= 400) throw Error("the Vita wouldn't let VitaminK in");
        ask("TYPE I");
    }
    std::vector<Remote> list(const std::string& path) {
        int n = ask("CWD " + path); if (n >= 400) throw Error("the Vita has no folder called " + path);
        open_data(); n = ask("LIST"); if (n >= 400) throw Error("the Vita couldn't list " + path);
        std::string all; char b[4096]; while (size_t k = data_.read(b, sizeof b)) { all.append(b, k); if (all.size() > 32u << 20) throw Error("there are too many files in " + path); }
        data_.shut(); if (n < 200) answer();
        std::vector<Remote> v; for (size_t at = 0; at < all.size();) { size_t e = std::min(all.find('\n', at), all.size()); if (auto r = entry(all.substr(at, e - at)); !r.name.empty()) v.push_back(r); at = e + 1; }
        return v;
    }
    template <class F> void get(const std::string& path, u64 from, F&& give) { // from: where to carry on
        open_data(); if (from && ask("REST " + std::to_string(from)) != 350) throw Error("");
        int n = ask("RETR " + path); if (n >= 400) throw Error("the Vita couldn't read " + path);
        std::vector<u8> b(1 << 18); while (size_t k = data_.read(b.data(), b.size())) give(b.data(), k);
        data_.shut(); if (n < 200 && (n = answer()) >= 400) throw Lost("the Vita couldn't finish sending " + path);
    }
private:
    sockaddr_in to_{}; Line talk_, data_; std::string said_;
    int answer() { // of one line, or of several that end with one that has a space after its number
        std::string first = talk_.line(); int n = std::atoi(first.c_str()); said_ = first;
        if (first.size() > 3 && first[3] == '-') for (std::string end = first.substr(0, 3) + " "; said_.compare(0, 4, end);) said_ = talk_.line();
        return n;
    }
    int ask(const std::string& s) { if (s.find_first_of("\r\n") != s.npos) throw Error("a file's name can't be used"); talk_.write(s + "\r\n"); return answer(); }
    void open_data() {
        if (ask("PASV") != 227) throw Error("the Vita wouldn't open a way to send files");
        size_t i = said_.find('('); unsigned v[6]{}; if (i == said_.npos || std::sscanf(said_.c_str() + i, "(%u,%u,%u,%u,%u,%u", v, v + 1, v + 2, v + 3, v + 4, v + 5) != 6) throw Error("the Vita's answer made no sense");
        sockaddr_in d = to_; d.sin_port = htons(u16(v[4] << 8 | (v[5] & 255))); data_.open(d); // (the address is the one we know, whatever it says)
    }
    static Remote entry(std::string s) { // drwxr-xr-x 1 vita vita 0 Jan 01 12:00 name
        if (!s.empty() && s.back() == '\r') s.pop_back();
        Remote r; if (s.size() < 10 || (s[0] != 'd' && s[0] != '-')) return r;
        size_t at = 0; std::string size; for (int k = 0; k < 8; k++) { size_t e = s.find(' ', at); if (e == s.npos) return r; if (k == 4) size = s.substr(at, e - at); at = s.find_first_not_of(' ', e); if (at == s.npos) return r; }
        r.name = s.substr(at); r.folder = s[0] == 'd'; r.size = std::strtoull(size.c_str(), nullptr, 10);
        while (!r.name.empty() && r.name.back() == '/') r.name.pop_back(); // (drives and some folders are shown with one)
        if (r.name == "." || r.name == ".." || r.name.find('/') != r.name.npos || r.name.find('\0') != r.name.npos) r.name.clear();
        return r;
    }
};
// As the Vita's FTP wants it: /ux0:/app/PCSB00866
std::string tidy(const std::string& p) { std::string s = "/"; for (char c : p) if (c != '/' || s.back() != '/') s += c; while (s.size() > 1 && s.back() == '/') s.pop_back(); return s.size() > 1 && s.back() == ':' ? s + "/" : s; }
std::string under(const std::string& a, const std::string& b) { return a.back() == '/' ? a + b : a + "/" + b; }
}

std::vector<Remote> vita_list(const std::string& address, const std::string& path) {
    Ftp f(address, nullptr); f.connect(); auto v = f.list(tidy(path));
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.folder != b.folder ? a.folder : a.name < b.name; }); return v;
}

size_t vita_fetch(const std::string& address, const std::string& path, const std::string& data, Adding& progress) {
    const std::string top = tidy(path); const fs::path home = data, into = home / "fetched", note = home / "fetched.txt"; std::error_code e;
    size_t colon = top.find(":/"); if (colon == top.npos || colon + 2 >= top.size()) throw Error("that's a whole drive. Choose the game's own folder on it");
    { std::string was; if (FILE* f = fopen(note.c_str(), "rb")) { char b[1024]; was.assign(b, fread(b, 1, sizeof b, f)); fclose(f); } // something else that was begun makes way
      if (was != top) { fs::remove_all(into, e); if (FILE* f = fopen(note.c_str(), "wb")) { fwrite(top.data(), 1, top.size(), f); fclose(f); } } }
    try {
        Ftp ftp(address, &progress); ftp.connect();
        struct File { std::string from, rel; u64 size; }; std::vector<File> files; std::vector<std::pair<std::string, int>> look{{top, 0}}; u64 total = 0; size_t have = 0;
        while (!look.empty()) {
            auto [dir, deep] = look.back(); look.pop_back(); if (deep > 24) throw Error("its folders go too deep");
            for (auto& r : ftp.list(dir)) {
                std::string p = under(dir, r.name), rel = p.substr(colon + 2); if (unwanted(rel)) continue;
                if (r.folder) { look.push_back({p, deep + 1}); continue; }
                if (files.size() > 100000) throw Error("that folder holds far too many files to be one game. Choose one nearer to it");
                const std::string low = [&] { std::string s = r.name; for (char& c : s) c = char(tolower(u8(c))); return s; }(); auto ends = [&](const char* x) { size_t n = std::strlen(x); return low.size() >= n && !low.compare(low.size() - n, n, x); };
                if (!ends(".bin") && !ends(".suprx") && !ends(".self") && !ends(".elf")) { std::error_code x; if (fs::file_size(home / rel, x) == r.size && !x) { have++; continue; } } // in the game already
                files.push_back({p, rel, r.size}); total += r.size;
            }
        }
        if (files.empty() && !have) throw Error("there are no files in it");
        // The small ones first, as they can tell us if it's all still locked, before the long wait
        std::sort(files.begin(), files.end(), [](auto& a, auto& b) { return a.size != b.size ? a.size < b.size : a.rel < b.rel; });
        fs::create_directories(into, e); auto room = fs::space(home, e); u64 here = 0; for (auto& f : files) { std::error_code x; u64 n = fs::file_size(into / f.rel, x); if (!x) here += std::min(n, f.size); }
        if (!e && room.available < total - here + (64u << 20)) throw Error(fmt("it needs %.1f GB of space, and there's only %.1f GB free", double(total - here) / 1e9, double(room.available) / 1e9));
        progress.all = std::max<u64>(total, 1); int left = 5; u64 best = 0; // tries, while it gets no further
        for (auto& f : files) {
            const fs::path to = into / f.rel; std::error_code x; fs::create_directories(to.parent_path(), x);
            const u64 before = progress.done;
            for (;;) {
                u64 at = fs::file_size(to, x); if (x || at > f.size) { at = 0; fs::remove(to, x); }
                progress.done = before + at; if (at == f.size && fs::exists(to, x)) break;
                std::unique_ptr<FILE, int (*)(FILE*)> out(fopen(to.c_str(), at ? "ab" : "wb"), fclose); if (!out) throw Error("a file couldn't be made: " + f.rel);
                try {
                    u64 got = at; ftp.get(f.from, at, [&](const u8* p, size_t n) { if (fwrite(p, 1, n, out.get()) != n) throw Error("the space ran out"); got += n; progress.done += n; if (progress.done > best) { best = progress.done; left = 5; } });
                    if (fclose(out.release())) throw Error("the space ran out");
                    if (got != f.size) throw Lost("the Vita didn't send all of " + f.rel);
                } catch (const Lost&) {
                    out.reset(); if (!--left) throw;
                    for (int i = 0; i < 20; i++) { if (progress.stop) throw Stop{}; std::this_thread::sleep_for(std::chrono::milliseconds(100)); }
                    try { ftp.connect(); } catch (const Lost&) { if (!--left) throw; }
                } catch (const Error& w) { if (*w.what()) throw; out.reset(); fs::remove(to, x); ftp.connect(); } // it can't carry on in the middle: from the start, then
            }
            if (still_locked(to.string())) { fs::remove_all(into, x); fs::remove(note, x); throw Error("these files are still encrypted. On the Vita, find the game's folder in VitaShell, press Triangle and choose \"Open decrypted\", then start its FTP from there and try again"); }
        }
        return files.size();
    } catch (const Stop&) { throw Error("Stopped. What had come so far is kept: fetch the same folder again to carry on"); }
}
