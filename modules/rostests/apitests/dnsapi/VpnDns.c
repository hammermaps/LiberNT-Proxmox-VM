/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Verify DNS server selection while a VPN DNS policy is active
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <winsock2.h>
#include <windns.h>
#include <apitest.h>

static void
CheckQuery(PCWSTR Name, PCSTR Expected)
{
    PDNS_RECORD Records = NULL, Record;
    DNS_STATUS Status;
    BOOL Found = FALSE;
    ULONG Address = Expected ? inet_addr(Expected) : 0;

    Status = DnsQuery_W(Name, DNS_TYPE_A, DNS_QUERY_WIRE_ONLY | DNS_QUERY_NO_HOSTS_FILE,
                        NULL, &Records, NULL);
    if (Expected)
    {
        ok(Status == ERROR_SUCCESS, "%ls returned %ld\n", Name, Status);
        for (Record = Records; Record; Record = Record->pNext)
        {
            if (Record->wType == DNS_TYPE_A && Record->Data.A.IpAddress == Address)
                Found = TRUE;
        }
        ok(Found, "%ls did not return %s\n", Name, Expected);
    }
    else
    {
        ok(Status != ERROR_SUCCESS, "%ls resolved through a system DNS server\n", Name);
        ok(Records == NULL, "%ls returned records for a rejected query\n", Name);
    }
    if (Records)
        DnsRecordListFree(Records, DnsFreeRecordList);
}

START_TEST(VpnDns)
{
    WCHAR Mode[16];
    DWORD Length = GetEnvironmentVariableW(L"LIBERNT_TEST_VPN_DNS", Mode, ARRAYSIZE(Mode));

    if (!Length)
    {
        skip("VPN DNS fixture is unavailable\n");
        return;
    }
    if (Length >= ARRAYSIZE(Mode))
    {
        ok(FALSE, "VPN DNS fixture mode is too long\n");
        return;
    }

    if (!lstrcmpW(Mode, L"system"))
    {
        CheckQuery(L"10-0-2-3.sslip.io", "10.0.2.3");
    }
    else if (!lstrcmpW(Mode, L"vpn"))
    {
        CheckQuery(L"wireguard-demo.test", "10.77.0.1");
        CheckQuery(L"10-0-2-3.sslip.io", NULL);
    }
    else
    {
        ok(FALSE, "Unknown VPN DNS fixture mode %ls\n", Mode);
    }
}
