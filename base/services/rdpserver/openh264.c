/*
 * PROJECT:     LiberNT RDP console server
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Load bundled OpenH264 and control its use by the RDP server
 * COPYRIGHT:   Copyright 2026 mikuta0407 <mikuta0407@mikuta0407.net>
 */

#include <assert.h>
#include "openh264.h"

static DWORD SetEnabled(DWORD value)
{
    HKEY key;
    LONG error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, OPENH264_PARAMETERS_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL);
    if (error) return (DWORD)error;
    error = RegSetValueExW(key, OPENH264_VALUE, 0, REG_DWORD, (const BYTE *)&value, sizeof(value));
    RegCloseKey(key);
    return (DWORD)error;
}

BOOL OpenH264Enabled(void)
{
    DWORD value = 0, size = sizeof(value), type;
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, OPENH264_PARAMETERS_KEY, 0, KEY_QUERY_VALUE, &key)) return FALSE;
    if (RegQueryValueExW(key, OPENH264_VALUE, NULL, &type, (BYTE *)&value, &size) || type != REG_DWORD) value = 0;
    RegCloseKey(key);
    return value != 0;
}

HMODULE OpenH264Load(void)
{
    WCHAR path[MAX_PATH];
    UINT length = GetSystemDirectoryW(path, ARRAYSIZE(path) - 24);
    if (!length || length >= ARRAYSIZE(path) - 24) return NULL;
    lstrcatW(path, L"\\rdpserver\\openh264.dll");
    return LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
}

static BOOL CALLBACK RunProbe(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    *context = ((OPENH264_PROBE)parameter)() ? once : NULL;
    return TRUE;
}

BOOL OpenH264Once(INIT_ONCE *once, OPENH264_PROBE probe)
{
    PVOID context = NULL;
    assert(once && probe);
    return InitOnceExecuteOnce(once, RunProbe, (PVOID)probe, &context) && context;
}

DWORD OpenH264SetEnabled(BOOL enabled)
{
    HMODULE module;
    if (enabled)
    {
        module = OpenH264Load();
        if (!module) return GetLastError() ? GetLastError() : ERROR_MOD_NOT_FOUND;
        FreeLibrary(module);
    }
    return SetEnabled(enabled ? 1 : 0);
}
