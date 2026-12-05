/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Real registry tests confined to a uniquely created HKCU test subtree.
 * Never changes the host's machine-name keys. */
#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#include "steam_computer_name.h"
static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line=%d %s\n", __LINE__, #c); failures++; } } while (0)
static void put(HKEY parent, const WCHAR *subkey, DWORD type, const void *data, DWORD size)
{
    HKEY key = NULL;
    CHECK(RegCreateKeyExW(parent, subkey, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL) == 0);
    if (key) { CHECK(RegSetValueExW(key, L"ComputerName", 0, type, data, size) == 0); RegCloseKey(key); }
}
static void expect_name(HKEY parent, const WCHAR *expected)
{
    WCHAR name[64]; DWORD type = 0, size = sizeof(name); HKEY key = NULL;
    CHECK(RegOpenKeyExW(parent, L"ActiveComputerName", 0, KEY_QUERY_VALUE, &key) == 0);
    if (!key) return;
    CHECK(RegQueryValueExW(key, L"ComputerName", NULL, &type, (BYTE *)name, &size) == 0);
    CHECK(type == REG_SZ && !wcscmp(name, expected)); RegCloseKey(key);
}
int main(void)
{
    WCHAR path[160]; HKEY parent = NULL; DWORD disposition = 0;
    swprintf(path, 160, L"Software\\OrbisDesk\\Tests\\ComputerName-%lu-%lu", GetCurrentProcessId(), GetTickCount());
    CHECK(steam_active_computer_name(HKEY_CURRENT_USER, path) == ERROR_FILE_NOT_FOUND);
    LONG rc = RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &parent, &disposition);
    if (rc || disposition != REG_CREATED_NEW_KEY) {
        printf("FAIL create test namespace rc=%ld disposition=%lu\n", rc, disposition);
        if (parent) RegCloseKey(parent);
        return 2;
    }
    static const WCHAR configured[] = L"ORBISTEST", changed[] = L"PENDING", active[] = L"KEPT";
    put(parent, L"ComputerName", REG_SZ, configured, sizeof(configured));
    CHECK(steam_active_computer_name(HKEY_CURRENT_USER, path) == 0);
    expect_name(parent, configured);
    put(parent, L"ComputerName", REG_SZ, changed, sizeof(changed));
    CHECK(steam_active_computer_name(HKEY_CURRENT_USER, path) == 0);
    expect_name(parent, configured); /* active name stays until the next boot */
    CHECK(RegDeleteKeyW(parent, L"ActiveComputerName") == 0);
    CHECK(steam_active_computer_name(HKEY_CURRENT_USER, path) == 0);
    expect_name(parent, changed);
    CHECK(RegDeleteKeyW(parent, L"ActiveComputerName") == 0);
    put(parent, L"ComputerName", REG_BINARY, changed, sizeof(changed));
    CHECK(steam_active_computer_name(HKEY_CURRENT_USER, path) == ERROR_INVALID_DATA);
    HKEY absent = NULL;
    CHECK(RegOpenKeyExW(parent, L"ActiveComputerName", 0, KEY_READ, &absent) == ERROR_FILE_NOT_FOUND);
    if (absent) RegCloseKey(absent);
    put(parent, L"ActiveComputerName", REG_SZ, active, sizeof(active));
    CHECK(steam_active_computer_name(HKEY_CURRENT_USER, path) == 0);
    expect_name(parent, active); /* configured value is invalid; active still wins */
    CHECK(RegDeleteKeyW(parent, L"ActiveComputerName") == 0);
    CHECK(RegDeleteKeyW(parent, L"ComputerName") == 0);
    CHECK(steam_active_computer_name(HKEY_CURRENT_USER, path) == ERROR_FILE_NOT_FOUND);
    RegCloseKey(parent);
    CHECK(RegDeleteKeyW(HKEY_CURRENT_USER, path) == 0);
    puts(failures ? "FAILED" : "OK"); return failures != 0;
}
