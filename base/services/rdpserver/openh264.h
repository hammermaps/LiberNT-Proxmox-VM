/*
 * PROJECT:     LiberNT RDP console server
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Download, check and remove Cisco's OpenH264 binary for the RDP console server
 * COPYRIGHT:   Copyright 2026 mikuta0407 <mikuta0407@mikuta0407.net>
 */

#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENH264_PARAMETERS_KEY L"SYSTEM\\CurrentControlSet\\Services\\LiberNTRDPServer\\Parameters"
#define OPENH264_VALUE L"OpenH264"
typedef BOOL (*OPENH264_PROBE)(void);

BOOL OpenH264Enabled(void);
HMODULE OpenH264Load(void);
BOOL OpenH264Once(INIT_ONCE *once, OPENH264_PROBE probe);
DWORD OpenH264SetEnabled(BOOL enabled);

#ifdef __cplusplus
}
#endif
