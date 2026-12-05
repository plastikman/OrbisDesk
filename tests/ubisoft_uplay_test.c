/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host check of OrbisDesk's uplay_r1.dll stand-in (native/ubisoft/uplay_r1.c): start, user, overlapped
 * savegames, an offline-only call. Built 32-bit with mingw and run under Wine by tools/test-ubisoft-standin.py. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)
#define GET(type, name) __typeof__(type) name = (__typeof__(type))(void *)GetProcAddress(dll, #name); CHECK(name != NULL)

typedef struct { unsigned user, completed; int result; } ovl;
typedef struct { void *data; unsigned size; } blob;
typedef struct { unsigned id; const char *name; unsigned size; } game;
typedef struct { unsigned count; game **list; } game_list;

int main(int argc, char **argv)
{
    HMODULE dll = LoadLibraryA(argc > 1 ? argv[1] : "uplay_r1.dll");
    if (!dll) { printf("FAIL load %lu\n", GetLastError()); return 1; }
    GET(int (__cdecl *)(unsigned, unsigned), UPLAY_Start);
    GET(int (__cdecl *)(void), UPLAY_Init);
    GET(int (__cdecl *)(void), UPLAY_Update);
    GET(int (__cdecl *)(void), UPLAY_Quit);
    GET(int (__cdecl *)(unsigned), UPLAY_USER_IsOwned);
    GET(int (__cdecl *)(void), UPLAY_USER_IsInOfflineMode);
    GET(const char *(__cdecl *)(void), UPLAY_USER_GetNameUtf8);
    GET(const char *(__cdecl *)(void), UPLAY_USER_GetAccountIdUtf8);
    GET(int (__cdecl *)(ovl *), UPLAY_HasOverlappedOperationCompleted);
    GET(int (__cdecl *)(ovl *, int *), UPLAY_GetOverlappedOperationResult);
    GET(int (__cdecl *)(unsigned, unsigned, unsigned *, ovl *), UPLAY_SAVE_Open);
    GET(int (__cdecl *)(unsigned, unsigned, const blob *, ovl *), UPLAY_SAVE_Write);
    GET(int (__cdecl *)(unsigned, const char *), UPLAY_SAVE_SetName);
    GET(int (__cdecl *)(unsigned), UPLAY_SAVE_Close);
    GET(int (__cdecl *)(unsigned, unsigned, unsigned, blob *, unsigned *, ovl *), UPLAY_SAVE_Read);
    GET(int (__cdecl *)(game_list **, ovl *), UPLAY_SAVE_GetSavegames);
    GET(int (__cdecl *)(game_list *), UPLAY_SAVE_ReleaseGameList);
    GET(int (__cdecl *)(unsigned, ovl *), UPLAY_SAVE_Remove);
    GET(int (__cdecl *)(unsigned, ovl *), UPLAY_OVERLAY_Show);
    GET(int (__cdecl *)(unsigned, ovl *), UPLAY_ACH_EarnAchievement);
    GET(int (__cdecl *)(char *), UPLAY_GetLastError);
    GET(int (__cdecl *)(unsigned, void **, ovl *), UPLAY_PRODUCT_GetProductList);
    GET(int (__cdecl *)(void *), UPLAY_PRODUCT_ReleaseProductList);
    if (failures) return 1;

    char appdata[MAX_PATH];
    snprintf(appdata, sizeof(appdata), "%s\\uplay-test-%lu", getenv("TEMP") ? getenv("TEMP") : "C:\\", GetCurrentProcessId());
    CreateDirectoryA(appdata, NULL);
    SetEnvironmentVariableA("APPDATA", appdata);

    CHECK(UPLAY_Start(46, 0) == 0);
    CHECK(UPLAY_Start(46, 0) == 0);
    CHECK(UPLAY_Init() == 1);
    CHECK(UPLAY_Update() == 1);
    CHECK(UPLAY_USER_IsOwned(46) == 1);
    CHECK(UPLAY_USER_IsInOfflineMode() == 1);
    CHECK(UPLAY_USER_GetNameUtf8()[0] != 0 && UPLAY_USER_GetAccountIdUtf8()[0] != 0);

    ovl o = {0};
    unsigned h = 0;
    CHECK(UPLAY_SAVE_Open(0, 1, &h, &o) == 0 && o.completed && o.result == 6);   /* slot 0 is reserved */
    memset(&o, 0, sizeof(o));
    CHECK(UPLAY_SAVE_Open(3, 0, &h, &o) == 0 && o.completed && o.result == 3);   /* missing */
    memset(&o, 0, sizeof(o));
    CHECK(UPLAY_SAVE_Open(3, 1, &h, &o) == 1 && h != 0);
    int r = -1;
    CHECK(UPLAY_HasOverlappedOperationCompleted(&o) && UPLAY_GetOverlappedOperationResult(&o, &r) && r == 0);
    static char data[5000];
    for (int i = 0; i < (int)sizeof(data); i++) data[i] = (char)(i * 13);
    blob in = {data, sizeof(data)};
    memset(&o, 0, sizeof(o));
    CHECK(UPLAY_SAVE_Write(h, sizeof(data), &in, &o) == 1 && o.completed && o.result == 0);
    blob small = {data, 10};
    memset(&o, 0, sizeof(o));
    CHECK(UPLAY_SAVE_Write(h, 20, &small, &o) == 0 && o.result == 1);   /* blob smaller than the count */
    CHECK(UPLAY_SAVE_SetName(h, "Rook Island") == 1);
    CHECK(UPLAY_SAVE_Close(h) == 1);

    game_list *list = NULL;
    memset(&o, 0, sizeof(o));
    CHECK(UPLAY_SAVE_GetSavegames(&list, &o) == 1 && list && o.completed && o.result == 0);
    if (list) {
        CHECK(list->count == 1);
        if (list->count == 1)
            CHECK(list->list[0]->id == 3 && list->list[0]->size == sizeof(data) && !strcmp(list->list[0]->name, "Rook Island"));
        CHECK(UPLAY_SAVE_ReleaseGameList(list) == 1);
    }

    memset(&o, 0, sizeof(o));
    CHECK(UPLAY_SAVE_Open(3, 0, &h, &o) == 1);
    static char back[100];
    blob out = {back, sizeof(back)};
    unsigned got = 0;
    memset(&o, 0, sizeof(o));
    CHECK(UPLAY_SAVE_Read(h, sizeof(back), 4000, &out, &got, &o) == 1 && got == sizeof(back) && !memcmp(back, data + 4000, sizeof(back)));
    CHECK(UPLAY_SAVE_Close(h) == 1);

    memset(&o, 0, sizeof(o));
    CHECK(UPLAY_SAVE_Remove(3, &o) == 1 && o.result == 0);
    memset(&o, 0, sizeof(o));
    CHECK(UPLAY_SAVE_Remove(3, &o) == 0 && o.result == 3);

    memset(&o, 0, sizeof(o));
    CHECK(UPLAY_OVERLAY_Show(1, &o) == 0 && o.completed && o.result == 2);   /* needs Ubisoft: connection error */
    char error[512];
    CHECK(UPLAY_GetLastError(error) == 1 && error[0]);
    CHECK(UPLAY_GetLastError(error) == 0);
    void *products = (void *)1;
    memset(&o, 0, sizeof(o));
    o.user = 123;
    CHECK(UPLAY_PRODUCT_GetProductList(0, &products, &o) == 0);
    CHECK(products == NULL && o.completed && o.result == 2 && o.user == 123);
    CHECK(UPLAY_GetLastError(error) == 1 && error[0]);
    memset(&o, 0, sizeof(o));
    CHECK(UPLAY_PRODUCT_GetProductList(0, NULL, &o) == 0 && o.completed && o.result == 1);
    products = (void *)1;
    CHECK(UPLAY_PRODUCT_GetProductList(0, &products, NULL) == 0 && products == NULL);
    CHECK(UPLAY_PRODUCT_ReleaseProductList(NULL) == 1);
    memset(&o, 0, sizeof(o));
    CHECK(UPLAY_ACH_EarnAchievement(5, &o) == 1 && o.result == 0);
    CHECK(UPLAY_Quit() == 1);

    printf(failures ? "FAILED %d\n" : "OK\n", failures);
    return failures != 0;
}
