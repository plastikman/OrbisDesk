/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The packaged prefix does not retain wineboot's volatile ActiveComputerName.
 * Initialize it from the configured name; preserve an existing active name
 * (including a pending rename). No hostname or hardware identity is invented. */
#ifndef STEAM_COMPUTER_NAME_H
#define STEAM_COMPUTER_NAME_H
#include <windows.h>

static LONG steam_active_computer_name(HKEY hive, const WCHAR *path)
{
    WCHAR name[MAX_COMPUTERNAME_LENGTH + 1];
    HKEY parent = NULL, key = NULL;
    DWORD size = sizeof(name), type = 0, disposition = 0;
    LONG rc = RegOpenKeyExW(hive, path, 0, KEY_READ | KEY_CREATE_SUB_KEY, &parent);
    if (rc) return rc;

    rc = RegOpenKeyExW(parent, L"ActiveComputerName", 0, KEY_QUERY_VALUE, &key);
    if (!rc) {
        rc = RegQueryValueExW(key, L"ComputerName", NULL, &type, (BYTE *)name, &size);
        RegCloseKey(key);
        if (!rc && (type != REG_SZ || size < sizeof(WCHAR) || size > sizeof(name) ||
                    size % sizeof(WCHAR) || name[size / sizeof(WCHAR) - 1] || !name[0]))
            rc = ERROR_INVALID_DATA;
        RegCloseKey(parent);
        return rc;
    }
    if (rc != ERROR_FILE_NOT_FOUND && rc != ERROR_PATH_NOT_FOUND) goto done;

    rc = RegOpenKeyExW(parent, L"ComputerName", 0, KEY_QUERY_VALUE, &key);
    if (rc) goto done;
    rc = RegQueryValueExW(key, L"ComputerName", NULL, &type, (BYTE *)name, &size);
    RegCloseKey(key);
    if (rc) goto done;
    if (type != REG_SZ || size < sizeof(WCHAR) || size > sizeof(name) ||
        size % sizeof(WCHAR) || name[size / sizeof(WCHAR) - 1] || !name[0]) {
        rc = ERROR_INVALID_DATA;
        goto done;
    }
    rc = RegCreateKeyExW(parent, L"ActiveComputerName", 0, NULL, REG_OPTION_VOLATILE,
                         KEY_SET_VALUE, NULL, &key, &disposition);
    if (rc) goto done;
    /* Another registration may have initialized it while we read the name. */
    if (disposition == REG_CREATED_NEW_KEY)
        rc = RegSetValueExW(key, L"ComputerName", 0, REG_SZ, (BYTE *)name, size);
    RegCloseKey(key);
    if (rc && disposition == REG_CREATED_NEW_KEY)
        RegDeleteKeyW(parent, L"ActiveComputerName");
done:
    RegCloseKey(parent);
    return rc;
}
#endif
