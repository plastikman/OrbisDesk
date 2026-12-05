/* SPDX-License-Identifier: GPL-3.0-or-later */
/* uplay_r1.dll: OrbisDesk's offline stand-in for Ubisoft's Uplay API r1 (Far Cry 3 and Far Cry 3 Blood Dragon
 * on Steam load it from <HKLM\SOFTWARE\Ubisoft\Launcher InstallDir>). Clean-room, from the documented interface
 * (docs/UBISOFT_STANDIN.md): every export __cdecl with the launcher DLL's name; UPLAY_Start/Startup answer 0
 * (started, keep running) and UPLAY_Init 1; the user is the Windows user, signed in offline, owning the game it
 * started with; savegames are the launcher's .save files under %APPDATA%\OrbisDesk\Ubisoft\savegames\<uplay id>,
 * done at once (the launcher's DLL does them locally too); everything that needs Ubisoft's servers (friends,
 * party, overlay, achievements list, avatars, chat, store, installer) answers as the launcher's DLL does when it
 * cannot reach the launcher: the overlapped completes with 2 (connection error) and the call returns 0.
 * Fire-and-forget calls (earning an achievement, metadata, presence) succeed and are logged. */
#include "ubi_common.h"
#include <stdlib.h>
#include <string.h>

const char ubi_dll_name[] = "uplay_r1";

typedef unsigned int uint;
typedef struct UPLAY_Overlapped { uint32_t user; uint32_t completed; int32_t result; } UPLAY_Overlapped;
typedef struct UPLAY_DataBlob { void *data; uint32_t size; } UPLAY_DataBlob;
typedef struct UPLAY_Event { uint32_t type; void *data; } UPLAY_Event;
typedef struct UPLAY_SAVE_Game { uint32_t id; const char *name; uint32_t size; } UPLAY_SAVE_Game;
typedef struct UPLAY_SAVE_GameList { uint32_t count; UPLAY_SAVE_Game **list; } UPLAY_SAVE_GameList;
typedef struct UPLAY_List { uint32_t count; void **list; } UPLAY_List;

enum { R_OK = 0, R_INVALID = 1, R_CONNECTION = 2, R_NOT_FOUND = 3, R_FAILED = 6, R_BUSY = 8 };

static uint32_t uplay_id;
static int started;
static char last_error[512];

static void set_error(const char *text)
{
    strncpy(last_error, text, sizeof(last_error) - 1);
    last_error[sizeof(last_error) - 1] = 0;
}

static void complete(UPLAY_Overlapped *o, int result)
{
    if (!o) return;
    o->result = result;
    *(volatile unsigned char *)&o->completed = 1;   /* result first, then completed, as the launcher's DLL */
}

/* a call that needs Ubisoft's servers, offline: as the launcher's DLL when it cannot reach the launcher */
static int offline(const char *what, UPLAY_Overlapped *o)
{
    ubi_log("%s -> offline", what);
    if (!o) {
        set_error("Overlapped is null.");
        return 0;
    }
    complete(o, R_CONNECTION);
    set_error("Couldn't connect to platform.");
    return 0;
}

static int offline_sync(const char *what)
{
    ubi_log("%s -> offline", what);
    set_error("Couldn't connect to platform.");
    return 0;
}

/* an empty list block, freed by the matching Release (malloc/free of this DLL) */
static void *empty_list(void)
{
    return calloc(1, sizeof(UPLAY_List));
}

/* ---- core ---- */

int __cdecl UPLAY_Start(uint32_t id, uint32_t flags)
{
    if (!started) {
        uplay_id = id;
        ubi_save_set_game(id);
        started = 1;
    }
    ubi_log("Start uplay_id=%u flags=%u -> 0 (offline)", id, flags);
    return 0;
}

int __cdecl UPLAY_Startup(uint32_t id, uint32_t version, const char *language)
{
    (void)language;
    ubi_log("Startup uplay_id=%u version=%u", id, version);
    return UPLAY_Start(id, 0);
}

int __cdecl UPLAY_Init(void)
{
    ubi_log("Init -> 1");
    return 1;
}

int __cdecl UPLAY_Quit(void) { ubi_log("Quit"); return 1; }
int __cdecl UPLAY_Update(void) { return 1; }
int __cdecl UPLAY_Release(void *p) { free(p); return 1; }
int __cdecl UPLAY_SetLanguage(uint32_t code) { ubi_log("SetLanguage %u", code); return code <= 21; }
int __cdecl UPLAY_SetGameSession(void *a, void *b, void *c) { (void)a; (void)b; (void)c; return 1; }
int __cdecl UPLAY_ClearGameSession(void) { return 1; }

int __cdecl UPLAY_GetLastError(char *out)
{
    if (!last_error[0] || !out) return 0;
    memcpy(out, last_error, strlen(last_error) + 1);
    last_error[0] = 0;
    return 1;
}

int __cdecl UPLAY_GetNextEvent(UPLAY_Event *out) { (void)out; return 0; }
int __cdecl UPLAY_PeekNextEvent(UPLAY_Event *out) { (void)out; return 0; }

/* FC3 imports these through upc_r1_loader.dll. The catalog is unsupported:
 * clear the result and complete with an error, rather than leave a null
 * function pointer or manufacture a successful product/entitlement list. */
int __cdecl UPLAY_PRODUCT_GetProductList(uint32_t flags, UPLAY_List **out, UPLAY_Overlapped *o)
{
    (void)flags;
    if (out) *out = NULL;
    if (o && !out) { complete(o, R_INVALID); return 0; }
    return offline("PRODUCT_GetProductList", o);
}

int __cdecl UPLAY_PRODUCT_ReleaseProductList(UPLAY_List *list) { free(list); return 1; }

int __cdecl UPLAY_HasOverlappedOperationCompleted(UPLAY_Overlapped *o)
{
    return o && *(volatile unsigned char *)&o->completed != 0;
}

int __cdecl UPLAY_GetOverlappedOperationResult(UPLAY_Overlapped *o, int *out)
{
    if (!o || !out || !*(volatile unsigned char *)&o->completed) return 0;
    *out = o->result;
    return 1;
}

/* ---- user ---- */

static const char *email(void) { return ""; }

const char *__cdecl UPLAY_USER_GetAccountIdUtf8(void) { return ubi_account_id(); }
const char *__cdecl UPLAY_USER_GetNameUtf8(void) { return ubi_user_name(); }
const char *__cdecl UPLAY_USER_GetUsernameUtf8(void) { return ubi_user_name(); }
const char *__cdecl UPLAY_USER_GetEmailUtf8(void) { return email(); }
const char *__cdecl UPLAY_USER_GetPasswordUtf8(void) { return ""; }
const char *__cdecl UPLAY_USER_GetTicketUtf8(void) { return ""; }
const char *__cdecl UPLAY_USER_GetCdKeyUtf8(uint32_t id) { (void)id; return ""; }

static int copy_out(char *out, const char *value, size_t size)
{
    if (!out) return 0;
    strncpy(out, value, size);
    out[size - 1] = 0;
    return 1;
}

int __cdecl UPLAY_USER_GetAccountId(char *out) { return copy_out(out, ubi_account_id(), 0x40); }
int __cdecl UPLAY_USER_GetUsername(char *out) { return copy_out(out, ubi_user_name(), 0x100); }
int __cdecl UPLAY_USER_GetEmail(char *out) { return copy_out(out, email(), 0x100); }
int __cdecl UPLAY_USER_GetPassword(char *out) { return copy_out(out, "", 0x40); }

int __cdecl UPLAY_USER_IsConnected(void) { return 0; }
int __cdecl UPLAY_USER_IsInOfflineMode(void) { return 1; }

int __cdecl UPLAY_USER_IsOwned(uint32_t id)
{
    ubi_log("USER_IsOwned %u -> 1", id);
    return 1;
}

int __cdecl UPLAY_USER_GetCdKeys(UPLAY_List **out, UPLAY_Overlapped *o)
{
    if (!o) return 0;
    if (!out) {
        complete(o, R_INVALID);
        return 0;
    }
    *out = empty_list();   /* no CD key: the account's key, if any, is Steam's */
    complete(o, *out ? R_OK : R_FAILED);
    ubi_log("USER_GetCdKeys -> none");
    return *out != NULL;
}

int __cdecl UPLAY_USER_ReleaseCdKeyList(void *list) { free(list); return 1; }
int __cdecl UPLAY_USER_GetCredentials(void *out, UPLAY_Overlapped *o) { (void)out; return offline("USER_GetCredentials", o); }

int __cdecl UPLAY_USER_GetCPUScore(uint32_t *out) { (void)out; set_error("Hardware score is not available"); return 0; }
int __cdecl UPLAY_USER_GetGPUScore(uint32_t *out) { (void)out; set_error("Hardware score is not available"); return 0; }
int __cdecl UPLAY_USER_GetGPUScoreConfidenceLevel(float *out) { (void)out; set_error("Hardware score is not available"); return 0; }
int __cdecl UPLAY_USER_GetConsumableItems(void **out) { (void)out; return offline_sync("USER_GetConsumableItems"); }
int __cdecl UPLAY_USER_ConsumeItem(const char *a, uint32_t b, uint32_t c, const char *d, UPLAY_Overlapped *o, void **e)
{ (void)a; (void)b; (void)c; (void)d; (void)e; return offline("USER_ConsumeItem", o); }
int __cdecl UPLAY_USER_ReleaseConsumeItemResult(void *r) { free(r); return 1; }
int __cdecl UPLAY_USER_SetGameSession(void *a, void *b, void *c) { (void)a; (void)b; (void)c; return 1; }
int __cdecl UPLAY_USER_ClearGameSession(void) { return 1; }

/* ---- savegames ---- */

static int save_result(int r)
{
    switch (r) {
    case UBI_SAVE_OK: return R_OK;
    case UBI_SAVE_BAD_SLOT: return R_FAILED;
    case UBI_SAVE_IN_USE: return R_BUSY;
    case UBI_SAVE_MISSING: return R_NOT_FOUND;
    default: return R_FAILED;
    }
}

int __cdecl UPLAY_SAVE_GetSavegames(UPLAY_SAVE_GameList **out, UPLAY_Overlapped *o)
{
    if (!o) return 0;
    if (!out) {
        complete(o, R_INVALID);
        return 0;
    }
    static ubi_save_entry entries[UBI_SAVE_MAX];
    const int count = ubi_save_list(entries, UBI_SAVE_MAX);
    /* one block: the list, its pointers, the games and their UTF-8 names */
    size_t bytes = sizeof(UPLAY_SAVE_GameList) + count * (sizeof(UPLAY_SAVE_Game *) + sizeof(UPLAY_SAVE_Game) + 3 * 257);
    char *block = calloc(1, bytes);
    if (!block) {
        complete(o, R_FAILED);
        return 0;
    }
    UPLAY_SAVE_GameList *list = (UPLAY_SAVE_GameList *)block;
    UPLAY_SAVE_Game **pointers = (UPLAY_SAVE_Game **)(list + 1);
    UPLAY_SAVE_Game *games = (UPLAY_SAVE_Game *)(pointers + count);
    char *names = (char *)(games + count);
    list->count = (uint32_t)count;
    list->list = count ? pointers : NULL;
    for (int i = 0; i < count; i++) {
        WideCharToMultiByte(CP_UTF8, 0, entries[i].name, -1, names, 3 * 257, NULL, NULL);
        games[i].id = entries[i].id;
        games[i].name = names;
        games[i].size = entries[i].size;
        pointers[i] = &games[i];
        names += 3 * 257;
    }
    *out = list;
    complete(o, R_OK);
    ubi_log("SAVE_GetSavegames -> %d", count);
    return 1;
}

int __cdecl UPLAY_SAVE_ReleaseGameList(UPLAY_SAVE_GameList *list) { free(list); return 1; }

/* the game's handle is ours + 1, so that 0 is never one */
int __cdecl UPLAY_SAVE_Open(uint32_t slot, uint32_t mode, uint32_t *handle, UPLAY_Overlapped *o)
{
    if (!o) return 0;
    if (!handle || mode > 1) {
        complete(o, R_INVALID);
        return 0;
    }
    if (!slot) {
        set_error("SlotId 0 is reserved");
        complete(o, R_FAILED);
        return 0;
    }
    int h = -1;
    const int r = ubi_save_open(slot, mode == 1 ? UBI_SAVE_WRITE : UBI_SAVE_READ, &h);
    if (r != UBI_SAVE_OK) {
        complete(o, save_result(r));
        return 0;
    }
    *handle = (uint32_t)h + 1;
    complete(o, R_OK);
    return 1;
}

int __cdecl UPLAY_SAVE_Close(uint32_t handle) { return ubi_save_close((int)handle - 1) == UBI_SAVE_OK; }

int __cdecl UPLAY_SAVE_Read(uint32_t handle, uint32_t bytes, uint32_t offset, UPLAY_DataBlob *out, uint32_t *read,
                            UPLAY_Overlapped *o)
{
    if (!o) return 0;
    if (!out || !read || !out->data || out->size < bytes) {
        complete(o, R_INVALID);
        return 0;
    }
    if (ubi_save_is_mode((int)handle - 1, UBI_SAVE_WRITE)) {
        complete(o, R_BUSY);
        return 0;
    }
    const int r = ubi_save_read((int)handle - 1, offset, out->data, bytes, read);
    complete(o, r == UBI_SAVE_OK ? R_OK : r == UBI_SAVE_BAD_SLOT ? R_INVALID : R_FAILED);
    return r == UBI_SAVE_OK;
}

int __cdecl UPLAY_SAVE_Write(uint32_t handle, uint32_t bytes, const UPLAY_DataBlob *buffer, UPLAY_Overlapped *o)
{
    if (!o) return 0;
    if (!buffer || !buffer->data || buffer->size < bytes) {
        complete(o, R_INVALID);
        return 0;
    }
    if (ubi_save_is_mode((int)handle - 1, UBI_SAVE_READ)) {
        complete(o, R_BUSY);
        return 0;
    }
    uint32_t done = 0;
    const int r = ubi_save_write((int)handle - 1, buffer->data, bytes, &done);
    complete(o, r == UBI_SAVE_OK ? R_OK : r == UBI_SAVE_BAD_SLOT ? R_INVALID : R_FAILED);
    return r == UBI_SAVE_OK;
}

int __cdecl UPLAY_SAVE_SetName(uint32_t handle, const char *name)
{
    WCHAR wide[257];
    if (!name || !MultiByteToWideChar(CP_UTF8, 0, name, -1, wide, 257)) return 0;
    if (!ubi_save_is_mode((int)handle - 1, UBI_SAVE_WRITE)) {
        set_error("Readonly handle");
        return 0;
    }
    return ubi_save_set_name((int)handle - 1, wide) == UBI_SAVE_OK;
}

int __cdecl UPLAY_SAVE_Remove(uint32_t slot, UPLAY_Overlapped *o)
{
    if (!o) return 0;
    if (!slot) {
        complete(o, R_INVALID);
        return 0;
    }
    const int r = ubi_save_remove(slot);
    complete(o, save_result(r));
    return r == UBI_SAVE_OK;
}

/* ---- achievements, metadata, presence: what the game reports offline is logged and accepted ---- */

int __cdecl UPLAY_ACH_EarnAchievement(uint32_t id, UPLAY_Overlapped *o)
{
    ubi_log("ACH_EarnAchievement %u (kept offline)", id);
    if (!o) return 0;
    complete(o, R_OK);
    return 1;
}
int __cdecl UPLAY_ACH_Write(void *achievement) { (void)achievement; ubi_log("ACH_Write"); return 1; }
int __cdecl UPLAY_ACH_GetAchievements(uint32_t filter, const char *account, void **out, UPLAY_Overlapped *o)
{ (void)filter; (void)account; (void)out; return offline("ACH_GetAchievements", o); }
int __cdecl UPLAY_ACH_ReleaseAchievementList(void *list) { free(list); return 1; }
int __cdecl UPLAY_ACH_GetAchievementImage(uint32_t id, void **out, UPLAY_Overlapped *o)
{ (void)id; (void)out; return offline("ACH_GetAchievementImage", o); }
int __cdecl UPLAY_ACH_ReleaseAchievementImage(void *image) { free(image); return 1; }

int __cdecl UPLAY_METADATA_SetSingleEventTag(const char *name, const char *value) { (void)name; (void)value; return 1; }
int __cdecl UPLAY_METADATA_SetContinuousTag(const char *name, const char *value) { (void)name; (void)value; return 1; }
int __cdecl UPLAY_METADATA_ClearContinuousTag(const char *name) { (void)name; return 1; }
int __cdecl UPLAY_PRESENCE_SetPresence(uint32_t id, void *tokens) { (void)id; (void)tokens; return 1; }

/* ---- everything that needs Ubisoft's servers ---- */

int __cdecl UPLAY_AVATAR_Get(const char *a, uint32_t b, void **c, UPLAY_Overlapped *o) { (void)a; (void)b; (void)c; return offline("AVATAR_Get", o); }
int __cdecl UPLAY_AVATAR_GetAvatarIdForCurrentUser(uint32_t *a, UPLAY_Overlapped *o) { (void)a; return offline("AVATAR_GetAvatarIdForCurrentUser", o); }
int __cdecl UPLAY_AVATAR_GetBitmap(uint32_t a, uint32_t b, void **c, UPLAY_Overlapped *o) { (void)a; (void)b; (void)c; return offline("AVATAR_GetBitmap", o); }
int __cdecl UPLAY_AVATAR_Release(void *p) { free(p); return 1; }

int __cdecl UPLAY_CHAT_Init(uint32_t flags) { (void)flags; return offline_sync("CHAT_Init"); }
int __cdecl UPLAY_CHAT_GetHistory(const char *a, uint32_t b, void **c, UPLAY_Overlapped *o) { (void)a; (void)b; (void)c; return offline("CHAT_GetHistory", o); }
int __cdecl UPLAY_CHAT_ReleaseHistoryList(void *p) { free(p); return 1; }
int __cdecl UPLAY_CHAT_SendMessage(const char *a, const char *b, void *c) { (void)a; (void)b; (void)c; return offline_sync("CHAT_SendMessage"); }
int __cdecl UPLAY_CHAT_SetMessagesRead(const char *a) { (void)a; return offline_sync("CHAT_SetMessagesRead"); }

int __cdecl UPLAY_FRIENDS_Init(uint32_t flags) { (void)flags; set_error("User is in offline mode"); ubi_log("FRIENDS_Init -> offline"); return 0; }
int __cdecl UPLAY_FRIENDS_GetFriendList(uint32_t filter, void **out) { (void)filter; (void)out; return offline_sync("FRIENDS_GetFriendList"); }
int __cdecl UPLAY_FRIENDS_RequestFriendship(const char *a, UPLAY_Overlapped *o) { (void)a; return offline("FRIENDS_RequestFriendship", o); }
int __cdecl UPLAY_FRIENDS_IsFriend(const char *a) { (void)a; return 0; }
int __cdecl UPLAY_FRIENDS_IsBlackListed(const char *a) { (void)a; return 0; }
int __cdecl UPLAY_FRIENDS_AddToBlackList(const char *a, UPLAY_Overlapped *o) { (void)a; return offline("FRIENDS_AddToBlackList", o); }
int __cdecl UPLAY_FRIENDS_RemoveFriendship(const char *a, UPLAY_Overlapped *o) { (void)a; return offline("FRIENDS_RemoveFriendship", o); }
int __cdecl UPLAY_FRIENDS_InviteToGame(const char *a, UPLAY_Overlapped *o) { (void)a; return offline("FRIENDS_InviteToGame", o); }
int __cdecl UPLAY_FRIENDS_ShowFriendSelectionUI(const char **a, uint32_t b, UPLAY_Overlapped *o, void **c) { (void)a; (void)b; (void)c; return offline("FRIENDS_ShowFriendSelectionUI", o); }
int __cdecl UPLAY_FRIENDS_ShowInviteFriendsToGameUI(const char **a, uint32_t b) { (void)a; (void)b; return offline_sync("FRIENDS_ShowInviteFriendsToGameUI"); }
int __cdecl UPLAY_FRIENDS_AddPlayedWith(const char *a, const char **b, uint32_t c) { (void)a; (void)b; (void)c; return offline_sync("FRIENDS_AddPlayedWith"); }
int __cdecl uplay_friends_enable_menu_item(uint32_t a, uint32_t b, uint32_t *c) { (void)a; (void)b; (void)c; return 0; }
int __cdecl uplay_friends_disable_menu_item(uint32_t a) { (void)a; return 0; }

int __cdecl UPLAY_INSTALLER_Init(uint32_t flags) { (void)flags; set_error("installer api is not available"); return 0; }
int __cdecl UPLAY_INSTALLER_AreChunksInstalled(const uint32_t *a, uint32_t b) { (void)a; (void)b; return 1; }
int __cdecl UPLAY_INSTALLER_GetChunks(void **out) { if (!out) return 0; *out = empty_list(); return *out != NULL; }
int __cdecl UPLAY_INSTALLER_GetChunkIdsFromTag(const char *a, void **out) { (void)a; if (!out) return 0; *out = empty_list(); return *out != NULL; }
int __cdecl UPLAY_INSTALLER_ReleaseChunkIdList(void *p) { free(p); return 1; }
int __cdecl UPLAY_INSTALLER_UpdateInstallOrder(const uint32_t *a, uint32_t b) { (void)a; (void)b; return 1; }
const char *__cdecl UPLAY_INSTALLER_GetLanguageUtf8(void) { return ""; }

int __cdecl UPLAY_OVERLAY_Show(uint32_t a, UPLAY_Overlapped *o) { (void)a; return offline("OVERLAY_Show", o); }
int __cdecl UPLAY_OVERLAY_SetShopUrl(const char *a, UPLAY_Overlapped *o) { (void)a; return offline("OVERLAY_SetShopUrl", o); }
int __cdecl UPLAY_OVERLAY_ShowShopUrl(const char *a) { (void)a; return offline_sync("OVERLAY_ShowShopUrl"); }
int __cdecl UPLAY_OVERLAY_ShowNotification(uint32_t a) { (void)a; return offline_sync("OVERLAY_ShowNotification"); }
int __cdecl UPLAY_OVERLAY_ShowFacebookAuthentication(const char *a, const char *b, UPLAY_Overlapped *o) { (void)a; (void)b; return offline("OVERLAY_ShowFacebookAuthentication", o); }

int __cdecl UPLAY_PARTY_Init(uint32_t flags) { (void)flags; return offline_sync("PARTY_Init"); }
int __cdecl UPLAY_PARTY_InviteToParty(const char *a, UPLAY_Overlapped *o) { (void)a; return offline("PARTY_InviteToParty", o); }
int __cdecl UPLAY_PARTY_PromoteToLeader(const char *a, UPLAY_Overlapped *o) { (void)a; return offline("PARTY_PromoteToLeader", o); }
int __cdecl UPLAY_PARTY_InvitePartyToGame(UPLAY_Overlapped *o) { return offline("PARTY_InvitePartyToGame", o); }
int __cdecl UPLAY_PARTY_IsInParty(const char *a) { (void)a; return 0; }
int __cdecl UPLAY_PARTY_IsPartyLeader(const char *a) { (void)a; return 0; }
int __cdecl UPLAY_PARTY_GetInGameMemberList(void **out) { (void)out; return offline_sync("PARTY_GetInGameMemberList"); }
int __cdecl UPLAY_PARTY_GetFullMemberList(void **out) { (void)out; return offline_sync("PARTY_GetFullMemberList"); }
int __cdecl UPLAY_PARTY_GetId(void) { return 0; }
int __cdecl UPLAY_PARTY_RespondToGameInvite(uint32_t a, uint32_t b) { (void)a; (void)b; return offline_sync("PARTY_RespondToGameInvite"); }
int __cdecl UPLAY_PARTY_ShowGameInviteOverlayUI(uint32_t a) { (void)a; return offline_sync("PARTY_ShowGameInviteOverlayUI"); }
int __cdecl UPLAY_PARTY_SetUserData(void *a) { (void)a; return offline_sync("PARTY_SetUserData"); }
int __cdecl uplay_party_set_guest(const char *a, UPLAY_Overlapped *o) { (void)a; (void)o; return 0; }
int __cdecl uplay_party_enable_menu_item(uint32_t a, uint32_t b, uint32_t *c) { (void)a; (void)b; (void)c; return 0; }
int __cdecl uplay_party_disable_menu_item(void) { return 0; }

int __cdecl UPLAY_WIN_GetActions(void **out, UPLAY_Overlapped *o) { (void)out; return offline("WIN_GetActions", o); }
int __cdecl UPLAY_WIN_GetRewards(void **out, UPLAY_Overlapped *o) { (void)out; return offline("WIN_GetRewards", o); }
int __cdecl UPLAY_WIN_GetUnitBalance(uint32_t *out, UPLAY_Overlapped *o) { (void)out; return offline("WIN_GetUnitBalance", o); }
int __cdecl UPLAY_WIN_SetActionsCompleted(const char **a, uint32_t b, UPLAY_Overlapped *o) { (void)a; (void)b; return offline("WIN_SetActionsCompleted", o); }
int __cdecl UPLAY_WIN_RefreshActions(void) { return offline_sync("WIN_RefreshActions"); }
int __cdecl UPLAY_WIN_ReleaseActionList(void *p) { free(p); return 1; }
int __cdecl UPLAY_WIN_ReleaseRewardList(void *p) { free(p); return 1; }
