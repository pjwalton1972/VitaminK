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
    h.add("SceNpMatching2", "sceNpMatching2RegisterSignalingCallback sceNpMatching2SignalingGetConnectionInfo sceNpMatching2GetRoomMemberDataInternal sceNpMatching2GetRoomDataExternalList sceNpMatching2GetUserInfoList sceNpMatching2SetRoomDataExternal sceNpMatching2SetRoomDataInternal sceNpMatching2GetRoomDataInternal sceNpMatching2LeaveRoom sceNpMatching2SetRoomMemberDataInternal sceNpMatching2SendRoomChatMessage sceNpMatching2SetUserInfo", signed_out);
    // Friends, and what they're playing
    h.add("SceNpBasic", "sceNpBasicInit sceNpBasicTerm sceNpBasicCheckCallback sceNpBasicRegisterHandler sceNpBasicUnregisterHandler", fine);
    h.add("SceNpBasic", "sceNpBasicGetBlockListEntries sceNpBasicGetPlaySessionLog sceNpBasicRecordPlaySessionLog sceNpBasicGetBlockListEntryCount sceNpBasicGetFriendOnlineStatus sceNpBasicSetInGamePresence sceNpBasicSendInGameDataMessage sceNpBasicGetFriendListEntryCount sceNpBasicGetGamePresenceOfFriend sceNpBasicGetPlaySessionLogSize sceNpBasicGetFriendListEntries", signed_out);
    h.add("SceNpMessage", "sceNpMessageInit sceNpMessageTerm", fine); h.add("SceNpMessage", "sceNpMessageSyncMessage sceNpMessageGetAttachedData sceNpMessageSetAttachedDataUsedFlag", signed_out);
    h.add("SceNpSnsFacebook", "sceNpSnsFacebookInit sceNpSnsFacebookTerm sceNpSnsFacebookAbortRequest sceNpSnsFacebookDeleteRequest", fine); h.add("SceNpSnsFacebook", "sceNpSnsFacebookCreateRequest sceNpSnsFacebookGetLongAccessToken", signed_out);
    // What a game keeps with Sony
    h.add("SceNpTus", "sceNpTusAbortRequest", fine);
    h.add("SceNpTus", "sceNpTusSetData sceNpTusGetData sceNpTusSetDataVUser sceNpTusGetDataVUser sceNpTusSetMultiSlotVariable sceNpTusGetMultiSlotVariable sceNpTusSetMultiSlotVariableVUser sceNpTusGetMultiSlotVariableVUser sceNpTusGetMultiSlotDataStatus sceNpTusGetMultiUserDataStatus sceNpTssGetData sceNpTusTryAndSetVariableAsync sceNpTusGetMultiSlotDataStatusAsync sceNpTusSetMultiSlotVariableAsync", signed_out);
    h.add("SceNpScore", "sceNpScoreAbortRequest", fine); h.add("SceNpScore", "sceNpScoreWaitAsync sceNpScoreRecordGameDataAsync sceNpScoreGetGameDataAsync sceNpScoreSetPlayerCharacterId sceNpScoreGetBoardInfo sceNpScoreGetRankingByNpId sceNpScoreGetRankingByNpIdAsync", signed_out);
    // Looking for rude words, finding people by name, and timing the connection
    h.add("SceNpUtility", "sceNpWordFilterInit sceNpWordFilterTerm sceNpWordFilterDeleteTitleCtx sceNpWordFilterDeleteRequest sceNpWordFilterAbortRequest sceNpWordFilterSetTimeout sceNpLookupInit sceNpLookupTerm sceNpBandwidthTestShutdown", fine);
    h.add("SceNpUtility", "sceNpWordFilterCreateTitleCtx sceNpWordFilterCreateRequest sceNpWordFilterSanitizeComment sceNpWordFilterSanitizeCommentAsync sceNpWordFilterCensorComment sceNpWordFilterCensorCommentAsync sceNpWordFilterPollAsync sceNpBandwidthTestInitStart sceNpBandwidthTestGetStatus", signed_out);
    // The store
    h.add("SceNpCommerce2", "sceNpCommerce2DestroyCtx sceNpCommerce2DestroyReq sceNpCommerce2AbortReq sceNpCommerce2DestroyGetCategoryContentsResult sceNpCommerce2DestroyGetProductInfoResult sceNpCommerce2ShowPsStoreIcon sceNpCommerce2HidePsStoreIcon sceNpCommerce2StopEmptyStoreCheck", fine);
    h.add("SceNpCommerce2", "sceNpCommerce2StartEmptyStoreCheck sceNpCommerce2CreateSessionCreateReq sceNpCommerce2CreateSessionStart sceNpCommerce2CreateSessionGetResult sceNpCommerce2GetSessionInfo sceNpCommerce2GetCategoryContentsCreateReq sceNpCommerce2GetCategoryContentsStart sceNpCommerce2GetCategoryContentsGetResult sceNpCommerce2GetProductInfoCreateReq sceNpCommerce2GetProductInfoStart sceNpCommerce2GetProductInfoGetResult sceNpCommerce2InitGetProductInfoResult sceNpCommerce2InitGetCategoryContentsResult "
        "sceNpCommerce2GetCategoryInfo sceNpCommerce2GetCategoryInfoFromContentInfo sceNpCommerce2GetContentInfo sceNpCommerce2GetContentRatingDescriptor sceNpCommerce2GetContentRatingInfoFromGameProductInfo sceNpCommerce2GetGameProductInfo sceNpCommerce2GetGameProductInfoFromContentInfo sceNpCommerce2GetGameSkuInfoFromGameProductInfo sceNpCommerce2GetPrice sceNpCommerce2GetShortfallOfLibhttpPool", signed_out);
    h.add("SceNpCommerce2", "sceNpCommerce2CreateCtx", +[](Env& e, u32, Ptr<u32> id) -> u32 { if (!id) return 0x80550D05; id.write(e, 1); return 0; }); // (this much needs nobody: a box saying that something has gone wrong comes up if it fails)
    h.add("SceNpCommon", "sceNpAuthGetEntitlementIdList sceNpAuthGetEntitlementById", signed_out); h.add("SceNpCommon", "sceNpSetPlatformType", fine);
    h.add("SceNpCommon", "sceNpCmpNpId", +[](Env& e, u32 a, u32 b) -> u32 { if (!a || !b) return 0x80550003; return std::memcmp(e.mem.host(a, 16), e.mem.host(b, 16), 16) ? 0x80550605 : 0; }); // the same name?
    h.add("SceNpManager", "sceNpManagerGetCachedParam", signed_out);
    h.add("SceNetCtl", "sceNetCtlGetNatInfo", +[](Env& e, u32 p) -> u32 { if (!p) return 0x80412102; std::memset(e.mem.host(p + 4, 12), 0, 12); return 0; }); // not looked into
    h.add("SceNearUtil", "sceNearOpenReceivedGiftData sceNearCloseReceivedGiftData sceNearReadReceivedGiftData sceNearReadDiscoveredGiftImage sceNearOpenDiscoveredGiftImage sceNearCloseDiscoveredGiftImage sceNearGetDiscoveredGiftInfo sceNearGetDiscoveredGiftStatus sceNearGetDiscoveredGiftSender sceNearLaunchNearAppForDownload sceNearLaunchNearAppForUpdate sceNearFinalizeAndLaunchNearApp sceNearDeleteGift sceNearDeleteDiscoveredGift", +[](Env&) { return NO_NEAR; });
    h.add("SceNetAdhocMatching", "sceNetAdhocMatchingInit sceNetAdhocMatchingTerm sceNetAdhocMatchingStop sceNetAdhocMatchingDelete", fine);
    h.add("SceNetAdhocMatching", "sceNetAdhocMatchingCreate sceNetAdhocMatchingStart sceNetAdhocMatchingSelectTarget sceNetAdhocMatchingCancelTarget sceNetAdhocMatchingCancelTargetWithOpt sceNetAdhocMatchingSetHelloOpt sceNetAdhocMatchingSendData sceNetAdhocMatchingGetMembers", +[](Env&, u32) { return NO_ADHOC; });
    h.add("SceNetCtl", "sceNetCtlAdhocUnregisterCallback sceNetCtlAdhocDisconnect", fine); h.add("SceAppMgrUser", "sceAppMgrSetNetworkDisconnectionWarningDialogState", fine); h.add("SceNetCtl", "sceNetCtlAdhocGetState", +[](Env& e, Ptr<u32> p) -> u32 { if (!p) return 0x80412102; p.write(e, 0); return 0; }); h.add("SceNetCtl", "sceNetCtlAdhocGetInAddr", +[](Env&, u32) { return 0x80412108u; }); h.add("SceNetCtl", "sceNetCtlAdhocGetPeerList", +[](Env& e, Ptr<u32> n, u32) { if (n) n.write(e, 0); return 0u; }); h.add("SceNetCtl", "sceNetCtlAdhocRegisterCallback", +[](Env& e, u32, u32, Ptr<u32> id) { if (id) id.write(e, 0); return 0u; });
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
