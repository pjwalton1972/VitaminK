// SPDX-License-Identifier: GPL-3.0-or-later
// Services that need PlayStation Network, or other Vitas nearby, or the home screen. There's no signing in here, so each
// starts up as it should and then says, as a Vita does, that nobody's signed in.
#include "hle.h"
#include <cstring>
#define K e.kernel

namespace {
constexpr u32 SIGNED_OUT = 0x8055050B, NO_ADHOC = 0x80413101, NO_NEAR = 0x80020005;
u32 fine(Env&, u32) { return 0; }
u32 signed_out(Env&, u32) { return SIGNED_OUT; }
}

void register_online(Hle& h) {
    // Tickets that prove who someone is to a game's own servers
    h.add("SceNpCommon", "sceNpAuthInit sceNpAuthTerm sceNpAuthDestroyRequest sceNpAuthAbortRequest", fine);
    h.add("SceNpCommon", "sceNpAuthCreateStartRequest sceNpAuthGetTicket sceNpAuthGetTicketParam", signed_out);
    h.add("SceNpManager", "sceNpManagerGetChatRestrictionFlag", signed_out);
    h.add("SceNpActivity", "sceNpActivityInit sceNpActivityTerm", fine); h.add("SceNpActivity", "sceNpActivityPostStatus", signed_out);
    // Score tables
    h.add("SceNpScore", "sceNpScoreInit sceNpScoreTerm sceNpScoreDeleteTitleCtx sceNpScoreDeleteRequest", fine);
    h.add("SceNpScore", "sceNpScoreCreateTitleCtx sceNpScoreCreateRequest sceNpScoreRecordScore sceNpScoreRecordScoreAsync sceNpScoreGetRankingByRange sceNpScoreGetRankingByRangeAsync sceNpScorePollAsync", signed_out);
    // Finding other players
    h.add("SceNpMatching2", "sceNpMatching2Init sceNpMatching2Term sceNpMatching2DestroyContext sceNpMatching2ContextStop sceNpMatching2AbortContextStart", fine);
    h.add("SceNpMatching2", "sceNpMatching2CreateContext sceNpMatching2ContextStart sceNpMatching2RegisterContextCallback sceNpMatching2RegisterRoomEventCallback sceNpMatching2RegisterRoomMessageCallback sceNpMatching2SetDefaultRequestOptParam sceNpMatching2GetServerLocal sceNpMatching2GetWorldInfoList sceNpMatching2SearchRoom sceNpMatching2CreateJoinRoom sceNpMatching2JoinRoom sceNpMatching2SendRoomMessage", signed_out);
    h.add("SceNetAdhocMatching", "sceNetAdhocMatchingInit sceNetAdhocMatchingTerm sceNetAdhocMatchingStop sceNetAdhocMatchingDelete", fine);
    h.add("SceNetAdhocMatching", "sceNetAdhocMatchingCreate sceNetAdhocMatchingStart sceNetAdhocMatchingSelectTarget", +[](Env&, u32) { return NO_ADHOC; });
    h.add("SceNetCtl", "sceNetCtlAdhocUnregisterCallback", fine); h.add("SceNetCtl", "sceNetCtlAdhocRegisterCallback", +[](Env& e, u32, u32, Ptr<u32> id) { if (id) id.write(e, 0); return 0u; });
    h.add("SceNetCtl", "sceNetCtlInetGetResult", +[](Env& e, u32, Ptr<u32> why) { if (why) why.write(e, 0); return 0u; });
    // Near: who else has been about, and gifts from them. These have no names that anyone's found, but they're in Near's library.
    for (const char* n : {"1aa394ba", "1ae3ec1c", "49a97d5f", "69ee6fb3", "76c4807c", "8095fdef", "88540cec", "9b3f2dce", "9fb9277b", "a412e9ca", "bf2bbe1f", "ca742b97", "e608000b"}) h.add("560d1608", n, +[](Env&) { return NO_NEAR; });
    h.add("SceNearUtil", "sceNearInitialize sceNearRefresh sceNearGetMyStatus sceNearGetNeighbors sceNearGetNewNeighbors sceNearGetRecentNeighbors sceNearGetLastNeighborFoundDateTime sceNearSetGift sceNearSetGift2 sceNearGetGift sceNearGetGiftStatus sceNearGetDiscoveredGifts", +[](Env&) { return NO_NEAR; });
    h.add("SceNearUtil", "sceNearFinalize", fine);
    // What a game puts on its page of the home screen, which isn't shown
    h.add("SceLiveAreaUtil", "sceLiveAreaReplaceAllSync sceLiveAreaReplaceAllAsync sceLiveAreaUpdateFrameSync sceLiveAreaUpdateFrameAsync", fine);
    h.add("SceLiveAreaUtil", "sceLiveAreaGetStatus", +[](Env& e, Ptr<u32> p) { if (p) p.write(e, 0); return 0u; });
    h.add("SceLiveAreaUtil", "sceLiveAreaGetFrameRevision", +[](Env& e, u32, Ptr<u32> p) { if (p) p.write(e, 0); return 0u; });
}
