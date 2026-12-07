/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Test loading of the bundled OpenH264 library
 * COPYRIGHT:   Copyright 2026 mikuta0407 <mikuta0407@mikuta0407.net>
 */

#include <apitest.h>
#include <wchar.h>
#include "openh264.h"

static void TestLoad(void)
{
    WCHAR system[MAX_PATH], expected[MAX_PATH], actual[MAX_PATH];
    HMODULE module;
    UINT length = GetSystemDirectoryW(system, ARRAYSIZE(system));
    ok(length != 0 && length < ARRAYSIZE(system), "GetSystemDirectoryW failed: %lu\n", GetLastError());
    if (!length || length >= ARRAYSIZE(system)) return;
    _snwprintf(expected, ARRAYSIZE(expected), L"%ls\\rdpserver\\openh264.dll", system);
    actual[0] = L'\0';
    module = OpenH264Load();
    ok(module != NULL, "the bundled OpenH264 library did not load: %lu\n", GetLastError());
    if (!module) return;
    length = GetModuleFileNameW(module, actual, ARRAYSIZE(actual));
    ok(length != 0 && length < ARRAYSIZE(actual), "GetModuleFileNameW failed: %lu\n", GetLastError());
    ok(!_wcsicmp(actual, expected), "loaded %ls instead of the bundled library %ls\n", actual, expected);
    FreeLibrary(module);
}

typedef struct ONCE_CALL
{
    INIT_ONCE Once;
    OPENH264_PROBE Probe;
    BOOL Result;
} ONCE_CALL;

static LONG Probes;

static BOOL ProbeLoaded(void)
{
    InterlockedIncrement(&Probes);
    return TRUE;
}

static BOOL ProbeMissing(void)
{
    InterlockedIncrement(&Probes);
    return FALSE;
}

static DWORD WINAPI CallOnce(PVOID parameter)
{
    ONCE_CALL *call = parameter;
    call->Result = OpenH264Once(&call->Once, call->Probe);
    return 0;
}

static void TestOnce(ONCE_CALL *call, OPENH264_PROBE probe, BOOL expected)
{
    HANDLE thread;
    UINT i;
    InitOnceInitialize(&call->Once);
    call->Probe = probe;
    Probes = 0;
    for (i = 1; i <= 2; ++i)
    {
        call->Result = !expected;
        thread = CreateThread(NULL, 0, CallOnce, call, 0, NULL);
        ok(thread != NULL, "CreateThread failed %lu\n", GetLastError());
        if (!thread) return;
        if (WaitForSingleObject(thread, 5000) != WAIT_OBJECT_0)
        {
            ok(FALSE, "call %u with a library that is %s did not return\n", i, expected ? "loaded" : "missing");
            CloseHandle(thread);
            return;
        }
        CloseHandle(thread);
        ok(call->Result == expected, "call %u returned %d\n", i, call->Result);
    }
    ok(Probes == 1, "the library was probed %ld times\n", Probes);
}

START_TEST(OpenH264)
{
    static ONCE_CALL loaded, missing;
    TestLoad();
    TestOnce(&loaded, ProbeLoaded, TRUE);
    TestOnce(&missing, ProbeMissing, FALSE);
}
