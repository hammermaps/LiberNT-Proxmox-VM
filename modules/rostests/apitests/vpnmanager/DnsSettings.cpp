/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test VPN DNS settings on both IP families
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <apitest.h>
#include <strsafe.h>
#include "dns_settings.h"

static ULONG ApplyCount;
static ULONG FailAt;
static NETIO_STATUS ApplyStatus;
static ULONG AppliedFlags[2];
static WCHAR AppliedServers[2][64];
static GUID ExpectedInterface;

static NETIO_STATUS NETIOAPI_API_
CaptureDnsSettings(GUID Interface, const DNS_INTERFACE_SETTINGS *Settings)
{
    ok(IsEqualGUID(Interface, ExpectedInterface), "interface id must be preserved\n");
    ok(ApplyCount < ARRAYSIZE(AppliedFlags), "no more than two settings are expected\n");
    if (ApplyCount >= ARRAYSIZE(AppliedFlags))
        return ERROR_INVALID_DATA;
    AppliedFlags[ApplyCount] = (ULONG)Settings->Flags;
    StringCchCopyW(AppliedServers[ApplyCount], ARRAYSIZE(AppliedServers[ApplyCount]), Settings->NameServer);
    ApplyCount++;
    return ApplyCount == FailAt ? ApplyStatus : NO_ERROR;
}

START_TEST(DnsSettings)
{
    WCHAR Ipv4Servers[] = L"10.0.0.53";
    WCHAR EmptyServers[] = L"";
    WCHAR Ipv6Servers[] = L"fd00::53";
    BOOL Result;

    ZeroMemory(&ExpectedInterface, sizeof(ExpectedInterface));
    ExpectedInterface.Data1 = 0x12345678;
    ApplyCount = 0;
    FailAt = 0;
    ApplyStatus = ERROR_ACCESS_DENIED;
    ZeroMemory(AppliedFlags, sizeof(AppliedFlags));
    ZeroMemory(AppliedServers, sizeof(AppliedServers));
    Result = WgApplyDnsSettings(ExpectedInterface, Ipv4Servers, EmptyServers, CaptureDnsSettings);
    ok(Result, "DNS settings must apply successfully\n");
    ok(ApplyCount == 2, "both address families must be updated, got %lu\n", ApplyCount);
    if (ApplyCount == 2)
    {
        ok(AppliedFlags[0] == DNS_SETTING_NAMESERVER, "IPv4 flags are %lx\n", AppliedFlags[0]);
        ok(!lstrcmpW(AppliedServers[0], Ipv4Servers), "IPv4 DNS servers are %ls\n", AppliedServers[0]);
        ok(AppliedFlags[1] == (DNS_SETTING_NAMESERVER | DNS_SETTING_IPV6), "IPv6 flags are %lx\n", AppliedFlags[1]);
        ok(AppliedServers[1][0] == UNICODE_NULL, "IPv6 DNS servers must be cleared\n");
    }

    ApplyCount = 0;
    ZeroMemory(AppliedFlags, sizeof(AppliedFlags));
    ZeroMemory(AppliedServers, sizeof(AppliedServers));
    Result = WgApplyDnsSettings(ExpectedInterface, Ipv4Servers, Ipv6Servers, CaptureDnsSettings);
    ok(Result, "dual-stack DNS settings must apply successfully\n");
    ok(ApplyCount == 2, "dual-stack DNS must update both families, got %lu\n", ApplyCount);
    if (ApplyCount == 2)
    {
        ok(!lstrcmpW(AppliedServers[0], Ipv4Servers), "IPv4 DNS servers are %ls\n", AppliedServers[0]);
        ok(!lstrcmpW(AppliedServers[1], Ipv6Servers), "IPv6 DNS servers are %ls\n", AppliedServers[1]);
    }

    ApplyCount = 0;
    FailAt = 2;
    ZeroMemory(AppliedFlags, sizeof(AppliedFlags));
    ZeroMemory(AppliedServers, sizeof(AppliedServers));
    Result = WgApplyDnsSettings(ExpectedInterface, Ipv4Servers, Ipv6Servers, CaptureDnsSettings);
    ok(!Result, "a failed family update must fail the operation\n");
    ok(ApplyCount == 2, "the failure must occur during the second family update, got %lu\n", ApplyCount);
}
