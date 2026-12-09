/*
 * PROJECT:     LiberNT VPN provider interface
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Provider ABI used by the VPN manager service
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <windows.h>

#define LIBERNT_VPN_PROVIDER_VERSION 1
#define LIBERNT_VPN_PROVIDER_ID_CHARS 64
#define LIBERNT_VPN_PROFILE_NAME_CHARS 128

typedef enum _LIBERNT_VPN_STARTUP_MODE
{
    LiberntVpnStartupDisabled = 0,
    LiberntVpnStartupSystem = 1,
    LiberntVpnStartupLogon = 2
} LIBERNT_VPN_STARTUP_MODE;

typedef enum _LIBERNT_VPN_CONNECTION_STATE
{
    LiberntVpnDisconnected = 0,
    LiberntVpnConnecting = 1,
    LiberntVpnConnected = 2,
    LiberntVpnDisconnecting = 3,
    LiberntVpnFailed = 4
} LIBERNT_VPN_CONNECTION_STATE;

typedef struct _LIBERNT_VPN_PROFILE
{
    ULONG Size;
    GUID Id;
    WCHAR ProviderId[LIBERNT_VPN_PROVIDER_ID_CHARS];
    WCHAR Name[LIBERNT_VPN_PROFILE_NAME_CHARS];
    LIBERNT_VPN_STARTUP_MODE StartupMode;
    LIBERNT_VPN_CONNECTION_STATE State;
    ULONG Flags;
} LIBERNT_VPN_PROFILE, *PLIBERNT_VPN_PROFILE;

#define LIBERNT_VPN_PROFILE_SYSTEM_SCOPE 0x00000001

typedef DWORD(WINAPI *LIBERNT_VPN_PROVIDER_CONNECT)(const LIBERNT_VPN_PROFILE *Profile,
                                                     const BYTE *Configuration,
                                                     ULONG ConfigurationBytes);
typedef DWORD(WINAPI *LIBERNT_VPN_PROVIDER_DISCONNECT)(const LIBERNT_VPN_PROFILE *Profile);
typedef DWORD(WINAPI *LIBERNT_VPN_PROVIDER_QUERY_STATE)(const LIBERNT_VPN_PROFILE *Profile,
                                                         LIBERNT_VPN_CONNECTION_STATE *State);

typedef struct _LIBERNT_VPN_PROVIDER_V1
{
    ULONG Size;
    ULONG Version;
    WCHAR Id[LIBERNT_VPN_PROVIDER_ID_CHARS];
    DWORD(WINAPI *Initialize)(VOID);
    VOID(WINAPI *Shutdown)(VOID);
    LIBERNT_VPN_PROVIDER_CONNECT Connect;
    LIBERNT_VPN_PROVIDER_DISCONNECT Disconnect;
    LIBERNT_VPN_PROVIDER_QUERY_STATE QueryState;
} LIBERNT_VPN_PROVIDER_V1, *PLIBERNT_VPN_PROVIDER_V1;

typedef const LIBERNT_VPN_PROVIDER_V1 *(WINAPI *LIBERNT_VPN_GET_PROVIDER_V1)(VOID);
