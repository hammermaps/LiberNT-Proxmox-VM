/*
 * PROJECT:     LiberNT VPN Manager Service
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     VPN machine profile access policy
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <libernt/vpnmanager.h>

static __inline BOOL
VpnCanOperateSystemProfile(ULONG Operation, BOOL IsSystemScope, BOOL IsAdministrator)
{
    if (!IsSystemScope || IsAdministrator)
        return TRUE;

    switch (Operation)
    {
        case LiberntVpnEnumerateProfiles:
        case LiberntVpnConnect:
        case LiberntVpnDisconnect:
        case LiberntVpnQueryStatus:
            return TRUE;
        default:
            return FALSE;
    }
}

static __inline BOOL
VpnCanDispatchProvider(BOOL ServiceStopping)
{
    return !ServiceStopping;
}
