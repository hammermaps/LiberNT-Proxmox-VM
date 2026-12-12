/*
 * PROJECT:     LiberNT VPN manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     VPN DNS policy shared with the system resolver
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#pragma once

#include <winsock2.h>
#include <ws2ipdef.h>

#define LIBERNT_VPN_DNS_KEY L"SYSTEM\\CurrentControlSet\\Services\\LiberntVpnSvc\\DnsPolicy"
#define LIBERNT_VPN_DNS_VALUE L"Interfaces"
#define LIBERNT_VPN_DNS_MAX_INTERFACES 32
#define LIBERNT_VPN_DNS_MAX_SERVERS 32

typedef struct _LIBERNT_VPN_DNS_INTERFACE
{
    ULONGLONG Luid;
    ULONG ServerCount;
    ULONG Reserved;
    SOCKADDR_INET Servers[LIBERNT_VPN_DNS_MAX_SERVERS];
} LIBERNT_VPN_DNS_INTERFACE, *PLIBERNT_VPN_DNS_INTERFACE;

#ifdef __cplusplus
extern "C" {
#endif

DWORD WINAPI DnsIntVpnDnsActive(_Out_ PBOOL Active);
DWORD WINAPI DnsIntResolveVpnEndpoint(_In_z_ PCWSTR Name, _Out_ PSOCKADDR_INET Address);

#ifdef __cplusplus
}
#endif
