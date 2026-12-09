/*
 * PROJECT:     LiberNT IP Helper API
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Per-interface DNS server settings
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "iphlpapi_private.h"
#include <netioapi.h>
#include <strsafe.h>
#include <ws2tcpip.h>

static DWORD
FormatInterfaceGuid(_In_ const GUID *Interface, _Out_writes_(GuidChars) PWSTR GuidText, _In_ SIZE_T GuidChars)
{
    HRESULT Result = StringCchPrintfW(GuidText, GuidChars,
                                      L"{%08lX-%04hX-%04hX-%02hhX%02hhX-%02hhX%02hhX%02hhX%02hhX%02hhX%02hhX}",
                                      Interface->Data1, Interface->Data2, Interface->Data3,
                                      Interface->Data4[0], Interface->Data4[1], Interface->Data4[2],
                                      Interface->Data4[3], Interface->Data4[4], Interface->Data4[5],
                                      Interface->Data4[6], Interface->Data4[7]);
    return SUCCEEDED(Result) ? NO_ERROR : ERROR_INSUFFICIENT_BUFFER;
}

static DWORD
OpenDnsInterfaceKey(_In_ const GUID *Interface, _In_ BOOL Ipv6, _In_ REGSAM Access, _Out_ PHKEY Key)
{
    WCHAR GuidText[40];
    WCHAR Path[160];
    DWORD Error = FormatInterfaceGuid(Interface, GuidText, ARRAYSIZE(GuidText));

    if (Error != NO_ERROR)
        return Error;
    if (FAILED(StringCchPrintfW(Path, ARRAYSIZE(Path),
                                Ipv6 ? L"SYSTEM\\CurrentControlSet\\Services\\Tcpip6\\Parameters\\Interfaces\\%s"
                                     : L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces\\%s",
                                GuidText)))
        return ERROR_INSUFFICIENT_BUFFER;
    if (Access & KEY_SET_VALUE)
        return RegCreateKeyExW(HKEY_LOCAL_MACHINE, Path, 0, NULL, 0, Access, NULL, Key, NULL);
    return RegOpenKeyExW(HKEY_LOCAL_MACHINE, Path, 0, Access, Key);
}

static BOOL
ValidateDnsServers(_In_ PCWSTR Servers, _In_ BOOL Ipv6)
{
    WCHAR AddressText[INET6_ADDRSTRLEN];
    SIZE_T Count = 0;
    PCWSTR Current = Servers;

    if (!Servers)
        return FALSE;
    while (*Current)
    {
        SIZE_T Length = 0;
        IN_ADDR Address4;
        IN6_ADDR Address6;
        int Parsed;

        while (*Current == L' ' || *Current == L'\t' || *Current == L',')
            Current++;
        if (!*Current)
            break;
        while (Current[Length] && Current[Length] != L' ' && Current[Length] != L'\t' && Current[Length] != L',')
        {
            if (++Length >= ARRAYSIZE(AddressText))
                return FALSE;
        }
        if (!Length || Length > ARRAYSIZE(AddressText) - 1)
            return FALSE;
        CopyMemory(AddressText, Current, Length * sizeof(WCHAR));
        AddressText[Length] = UNICODE_NULL;
        Parsed = Ipv6 ? InetPtonW(AF_INET6, AddressText, &Address6) : InetPtonW(AF_INET, AddressText, &Address4);
        if (Parsed != 1 || ++Count > 16)
            return FALSE;
        Current += Length;
    }
    return Count != 0 || !*Servers;
}

NETIO_STATUS NETIOAPI_API_
SetInterfaceDnsSettings(_In_ GUID Interface, _In_ const DNS_INTERFACE_SETTINGS *Settings)
{
    HKEY Key;
    BOOL Ipv6;
    DWORD Error;
    SIZE_T Chars;

    if (!Settings || Settings->Version != DNS_INTERFACE_SETTINGS_VERSION1 ||
        (Settings->Flags & ~(DNS_SETTING_IPV6 | DNS_SETTING_NAMESERVER)) ||
        !(Settings->Flags & DNS_SETTING_NAMESERVER) ||
        Settings->Domain || Settings->SearchList || Settings->RegistrationEnabled ||
        Settings->RegisterAdapterName || Settings->EnableLLMNR || Settings->QueryAdapterName ||
        Settings->ProfileNameServer)
        return ERROR_INVALID_PARAMETER;
    if (!ValidateDnsServers(Settings->NameServer, (Settings->Flags & DNS_SETTING_IPV6) != 0))
        return ERROR_INVALID_PARAMETER;
    Ipv6 = (Settings->Flags & DNS_SETTING_IPV6) != 0;
    Error = OpenDnsInterfaceKey(&Interface, Ipv6, KEY_SET_VALUE, &Key);
    if (Error != ERROR_SUCCESS)
        return Error;
    Chars = lstrlenW(Settings->NameServer);
    if (Chars == 0)
        Error = RegDeleteValueW(Key, L"NameServer");
    else
        Error = RegSetValueExW(Key, L"NameServer", 0, REG_SZ,
                               (const BYTE *)Settings->NameServer, (DWORD)((Chars + 1) * sizeof(WCHAR)));
    RegCloseKey(Key);
    return Error == ERROR_FILE_NOT_FOUND ? NO_ERROR : Error;
}

NETIO_STATUS NETIOAPI_API_
GetInterfaceDnsSettings(_In_ GUID Interface, _Inout_ DNS_INTERFACE_SETTINGS *Settings)
{
    HKEY Key = NULL;
    DWORD Error;
    DWORD Type;
    DWORD Bytes = 0;
    BOOL Ipv6 = FALSE;

    if (!Settings || Settings->Flags != 0)
        return ERROR_INVALID_PARAMETER;
    if (Settings->Version != DNS_INTERFACE_SETTINGS_VERSION1)
        return ERROR_NOT_SUPPORTED;
    Settings->Flags = 0;
    Settings->Domain = NULL;
    Settings->NameServer = NULL;
    Settings->SearchList = NULL;
    Settings->RegistrationEnabled = 0;
    Settings->RegisterAdapterName = 0;
    Settings->EnableLLMNR = 0;
    Settings->QueryAdapterName = 0;
    Settings->ProfileNameServer = NULL;
    Error = OpenDnsInterfaceKey(&Interface, FALSE, KEY_QUERY_VALUE, &Key);
    if (Error == ERROR_SUCCESS)
    {
        Error = RegQueryValueExW(Key, L"NameServer", NULL, &Type, NULL, &Bytes);
        if (Error == ERROR_SUCCESS && Type == REG_SZ && Bytes >= sizeof(WCHAR) && !(Bytes % sizeof(WCHAR)))
            goto Allocate;
        RegCloseKey(Key);
        Key = NULL;
    }
    else if (Error != ERROR_FILE_NOT_FOUND)
    {
        return Error;
    }
    Ipv6 = TRUE;
    Error = OpenDnsInterfaceKey(&Interface, TRUE, KEY_QUERY_VALUE, &Key);
    if (Error == ERROR_FILE_NOT_FOUND)
        return NO_ERROR;
    if (Error != ERROR_SUCCESS)
        return Error;
    Error = RegQueryValueExW(Key, L"NameServer", NULL, &Type, NULL, &Bytes);
    if (Error != ERROR_SUCCESS || Type != REG_SZ || Bytes < sizeof(WCHAR) || (Bytes % sizeof(WCHAR)))
    {
        RegCloseKey(Key);
        if (Error == ERROR_FILE_NOT_FOUND)
            return NO_ERROR;
        return Error == ERROR_SUCCESS ? ERROR_INVALID_DATA : Error;
    }

Allocate:
    Settings->NameServer = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Bytes + sizeof(WCHAR));
    if (!Settings->NameServer)
    {
        RegCloseKey(Key);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    Error = RegQueryValueExW(Key, L"NameServer", NULL, &Type,
                             (BYTE *)Settings->NameServer, &Bytes);
    RegCloseKey(Key);
    if (Error != ERROR_SUCCESS || Type != REG_SZ ||
        !ValidateDnsServers(Settings->NameServer, Ipv6))
    {
        HeapFree(GetProcessHeap(), 0, Settings->NameServer);
        Settings->NameServer = NULL;
        return Error == ERROR_SUCCESS ? ERROR_INVALID_DATA : Error;
    }
    Settings->Flags = DNS_SETTING_NAMESERVER | (Ipv6 ? DNS_SETTING_IPV6 : 0);
    return NO_ERROR;
}

VOID
FreeInterfaceDnsSettings(_Inout_ DNS_INTERFACE_SETTINGS *Settings)
{
    if (!Settings)
        return;
    if (Settings->Domain)
        HeapFree(GetProcessHeap(), 0, Settings->Domain);
    if (Settings->NameServer)
        HeapFree(GetProcessHeap(), 0, Settings->NameServer);
    if (Settings->SearchList)
        HeapFree(GetProcessHeap(), 0, Settings->SearchList);
    if (Settings->ProfileNameServer)
        HeapFree(GetProcessHeap(), 0, Settings->ProfileNameServer);
    Settings->Domain = NULL;
    Settings->NameServer = NULL;
    Settings->SearchList = NULL;
    Settings->ProfileNameServer = NULL;
}
