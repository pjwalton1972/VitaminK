// SPDX-License-Identifier: GPL-3.0-or-later
// SceHttp, as it is on a Vita that can't reach anyone: requests can be put together, and sending one says that the network's at fault.
#include "hle.h"
#include <cstring>
#include <cctype>
#include <map>

static constexpr u32 BEFORE_INIT = 0x80431001, ALREADY = 0x80431020, BAD_ID = 0x80431100, BAD_VALUE = 0x804311FE, NETWORK = 0x80431063, BEFORE_SEND = 0x80431065, UNKNOWN_SCHEME = 0x80431061;
static bool ready; static std::map<u32, u32> things; static u32 next_id; // what each is part of
static u32 make(u32 parent, bool top = false) { if (!ready) return BEFORE_INIT; if (!top && !things.count(parent)) return BAD_ID; things[++next_id] = parent; return next_id; }
static u32 known(u32 id) { return !ready ? BEFORE_INIT : things.count(id) ? 0 : BAD_ID; }
static u32 forget(Env&, u32 id) { u32 r = known(id); if (!r) things.erase(id); return r; }

void register_http(Hle& h) {
    const char *H = "SceHttp", *S = "SceSsl"; ready = false; things.clear(); next_id = 0;
    h.add("SceHttp", "sceHttpUriEscape", +[](Env& e, u32 out, Ptr<u32> need, u32 room, Str in) -> u32 {
        std::string o; for (char c : in.get(e)) if (std::isalnum(u8(c)) || (c && std::strchr("-_.~", c))) o += c; else o += fmt("%%%02X", u8(c));
        if (need) need.write(e, u32(o.size() + 1)); if (!out) return 0; if (room < o.size() + 1) return 0x80431022; std::memcpy(e.mem.host(out, u32(o.size() + 1)), o.c_str(), o.size() + 1); return 0; });
    h.add(H, "sceHttpInit", +[](Env&, u32) { if (ready) return ALREADY; ready = true; return 0u; });
    h.add(H, "sceHttpTerm", +[](Env&) { if (!ready) return BEFORE_INIT; ready = false; things.clear(); return 0u; });
    h.add(H, "sceHttpCreateTemplate", +[](Env&, u32, i32, i32) { return make(0, true); });
    h.add(H, "sceHttpCreateConnection sceHttpCreateRequest", +[](Env&, u32 id) { return make(id); });
    h.add(H, "sceHttpCreateConnectionWithURL", +[](Env& e, u32 id, Str url, i32) -> u32 { if (!url.addr) return BAD_VALUE; std::string s = url.get(e); return s.rfind("http://", 0) && s.rfind("https://", 0) ? UNKNOWN_SCHEME : make(id); });
    h.add(H, "sceHttpCreateRequestWithURL", +[](Env&, u32 id, i32, Str url) -> u32 { return url.addr ? make(id) : BAD_VALUE; });
    h.add(H, "sceHttpDeleteTemplate sceHttpDeleteConnection sceHttpDeleteRequest", forget);
    h.add(H, "sceHttpSetAuthEnabled sceHttpSetAutoRedirect sceHttpSetResolveTimeOut sceHttpSetResolveRetry sceHttpSetConnectTimeOut sceHttpSetSendTimeOut sceHttpSetRecvTimeOut sceHttpAddRequestHeader sceHttpRemoveRequestHeader "
        "sceHttpSetResponseHeaderMaxSize sceHttpSetRequestContentLength sceHttpSetCookieEnabled sceHttpAbortRequest sceHttpSetAuthInfoCallback sceHttpSetRedirectCallback sceHttpSetCookieRecvCallback sceHttpSetCookieSendCallback sceHttpsSetSslCallback", +[](Env&, u32 id) { return known(id); });
    h.add(H, "sceHttpSendRequest", +[](Env&, u32 id, u32, u32) { u32 r = known(id); return r ? r : NETWORK; });
    h.add(H, "sceHttpGetResponseContentLength sceHttpGetStatusCode sceHttpGetAllResponseHeaders sceHttpReadData", +[](Env&, u32 id) { u32 r = known(id); return r ? r : BEFORE_SEND; });
    h.add(H, "sceHttpsLoadCert sceHttpsUnloadCert sceHttpsEnableOption sceHttpsDisableOption", +[](Env&) { return ready ? 0u : BEFORE_INIT; });
    h.add(H, "sceHttpsGetSslError", +[](Env& e, u32 id, Ptr<u32> n, Ptr<u32> detail) { u32 r = known(id); if (!r) { if (n) n.write(e, 0); if (detail) detail.write(e, 0); } return r; });
    h.add(S, "sceSslInit sceSslTerm", +[](Env&) { return 0u; });
}
