/*
 * PROJECT:     LiberNT WireGuard VPN provider
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Apply tunnel DNS servers to both network families
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <windows.h>
#include <netioapi.h>

typedef NETIO_STATUS(NETIOAPI_API_ *WG_SET_DNS_SETTINGS_FN)(GUID, const DNS_INTERFACE_SETTINGS *);

static BOOL
WgApplyDnsSettings(GUID Interface, PCWSTR Ipv4Servers, PCWSTR Ipv6Servers,
                   WG_SET_DNS_SETTINGS_FN ApplySettings)
{
    for (ULONG Family = 0; Family < 2; Family++)
    {
        DNS_INTERFACE_SETTINGS Settings;
        PCWSTR Servers = Family ? Ipv6Servers : Ipv4Servers;

        ZeroMemory(&Settings, sizeof(Settings));
        Settings.Version = DNS_INTERFACE_SETTINGS_VERSION1;
        Settings.Flags = DNS_SETTING_NAMESERVER | (Family ? DNS_SETTING_IPV6 : 0);
        Settings.NameServer = (PWSTR)Servers;
        if (ApplySettings(Interface, &Settings) != NO_ERROR)
            return FALSE;
    }
    return TRUE;
}
