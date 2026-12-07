/*
 * PROJECT:     LiberNT OpenH264 build support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Provide the gettimeofday compatibility entry used by OpenH264
 * COPYRIGHT:   Copyright 2026 mikuta0407 <mikuta0407@mikuta0407.net>
 */

#include <windows.h>
#include <sys/time.h>

int __cdecl gettimeofday(struct timeval *value, void *timezone)
{
    FILETIME fileTime;
    ULARGE_INTEGER ticks;
    ULONGLONG unixTicks;
    (void)timezone;
    if (!value) return -1;
    GetSystemTimePreciseAsFileTime(&fileTime);
    ticks.LowPart = fileTime.dwLowDateTime;
    ticks.HighPart = fileTime.dwHighDateTime;
    unixTicks = ticks.QuadPart - 116444736000000000ULL;
    value->tv_sec = (long)(unixTicks / 10000000ULL);
    value->tv_usec = (long)((unixTicks % 10000000ULL) / 10ULL);
    return 0;
}
