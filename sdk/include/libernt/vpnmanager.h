/*
 * PROJECT:     LiberNT VPN manager protocol
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Fixed-size IPC protocol for Settings, Explorer and the VPN service
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <vpnprovider.h>

#define LIBERNT_VPN_PIPE_NAME L"\\\\.\\pipe\\LiberNT.VpnManager.v1"
#define LIBERNT_VPN_PROTOCOL_VERSION 1
#define LIBERNT_VPN_MAX_PROFILES 32
#define LIBERNT_VPN_MAX_CONFIGURATION_BYTES 32768

typedef enum _LIBERNT_VPN_OPERATION
{
    LiberntVpnEnumerateProfiles = 1,
    LiberntVpnSaveProfile = 2,
    LiberntVpnDeleteProfile = 3,
    LiberntVpnConnect = 4,
    LiberntVpnDisconnect = 5,
    LiberntVpnSetStartupMode = 6,
    LiberntVpnQueryStatus = 7
} LIBERNT_VPN_OPERATION;

typedef struct _LIBERNT_VPN_REQUEST
{
    ULONG Size;
    ULONG Version;
    ULONG Operation;
    ULONG ConfigurationBytes;
    ULONG ProfileFlags;
    GUID ProfileId;
    WCHAR ProviderId[LIBERNT_VPN_PROVIDER_ID_CHARS];
    WCHAR Name[LIBERNT_VPN_PROFILE_NAME_CHARS];
    LIBERNT_VPN_STARTUP_MODE StartupMode;
} LIBERNT_VPN_REQUEST, *PLIBERNT_VPN_REQUEST;

typedef struct _LIBERNT_VPN_REPLY
{
    ULONG Size;
    ULONG Version;
    DWORD Error;
    ULONG ProfileCount;
    LIBERNT_VPN_PROFILE Profiles[LIBERNT_VPN_MAX_PROFILES];
} LIBERNT_VPN_REPLY, *PLIBERNT_VPN_REPLY;
