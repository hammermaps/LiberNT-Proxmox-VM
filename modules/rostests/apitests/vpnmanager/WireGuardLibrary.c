/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test WireGuard adapter creation, configuration and removal
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <apitest.h>
#include <string.h>
#include <strsafe.h>
#include <winuser.h>
#include "../../../../drivers/network/wireguardnt/api/wireguard.h"

static void
TestTcpipBinding(HMODULE Module, WIREGUARD_ADAPTER_HANDLE Adapter)
{
    WIREGUARD_GET_ADAPTER_LUID_FUNC *GetAdapterLuid;
    NET_LUID Luid = {0};
    NET_IFINDEX Index = 0;
    MIB_IPINTERFACE_ROW Interface;
    MIB_UNICASTIPADDRESS_ROW Address;
    ULONG Status;
    IN_ADDR TestAddress;

    GetAdapterLuid = (WIREGUARD_GET_ADAPTER_LUID_FUNC *)GetProcAddress(Module, "WireGuardGetAdapterLUID");
    ok(GetAdapterLuid != NULL, "WireGuardGetAdapterLUID is not exported\n");
    if (!GetAdapterLuid)
        return;

    GetAdapterLuid(Adapter, &Luid);
    ok(Luid.Value != 0, "Adapter LUID is zero\n");
    if (!Luid.Value)
        return;

    Status = ConvertInterfaceLuidToIndex(&Luid, &Index);
    ok(Status == NO_ERROR && Index != 0, "LUID conversion returned %lu, index %lu\n", Status, Index);
    if (Status != NO_ERROR || !Index)
        return;

    InitializeIpInterfaceEntry(&Interface);
    Interface.Family = AF_INET;
    Interface.InterfaceLuid = Luid;
    Status = GetIpInterfaceEntry(&Interface);
    ok(Status == NO_ERROR, "IPv4 interface lookup returned %lu\n", Status);
    if (Status != NO_ERROR)
        return;
    ok(Interface.InterfaceIndex == Index, "IPv4 interface index %lu, expected %lu\n",
       Interface.InterfaceIndex, Index);

    InitializeUnicastIpAddressEntry(&Address);
    TestAddress.s_addr = htonl(0xc0000202);
    Address.Address.Ipv4.sin_family = AF_INET;
    Address.Address.Ipv4.sin_addr = TestAddress;
    Address.InterfaceLuid = Luid;
    Address.OnLinkPrefixLength = 24;
    Address.DadState = IpDadStatePreferred;
    Status = CreateUnicastIpAddressEntry(&Address);
    ok(Status == NO_ERROR, "Creating IPv4 address returned %lu\n", Status);
    if (Status != NO_ERROR)
        return;

    InitializeUnicastIpAddressEntry(&Address);
    Address.Address.Ipv4.sin_family = AF_INET;
    Address.Address.Ipv4.sin_addr = TestAddress;
    Address.InterfaceLuid = Luid;
    Status = GetUnicastIpAddressEntry(&Address);
    ok(Status == NO_ERROR, "Looking up IPv4 address returned %lu\n", Status);
    if (Status == NO_ERROR)
    {
        ok(Address.InterfaceIndex == Index, "Address interface index %lu, expected %lu\n",
           Address.InterfaceIndex, Index);
        ok(Address.OnLinkPrefixLength == 24, "IPv4 address prefix is %u\n", Address.OnLinkPrefixLength);
    }
    Status = DeleteUnicastIpAddressEntry(&Address);
    ok(Status == NO_ERROR, "Deleting IPv4 address returned %lu\n", Status);
}

static void
TestConfiguration(HMODULE Module, WIREGUARD_ADAPTER_HANDLE Adapter)
{
    WIREGUARD_SET_CONFIGURATION_FUNC *SetConfiguration;
    WIREGUARD_GET_CONFIGURATION_FUNC *GetConfiguration;
    WIREGUARD_INTERFACE Config = {0};
    DWORD Bytes = sizeof(Config);
    BOOL Result;

    SetConfiguration = (WIREGUARD_SET_CONFIGURATION_FUNC *)GetProcAddress(Module, "WireGuardSetConfiguration");
    GetConfiguration = (WIREGUARD_GET_CONFIGURATION_FUNC *)GetProcAddress(Module, "WireGuardGetConfiguration");
    ok(SetConfiguration != NULL, "WireGuardSetConfiguration is not exported\n");
    ok(GetConfiguration != NULL, "WireGuardGetConfiguration is not exported\n");
    if (!SetConfiguration || !GetConfiguration)
        return;

    Config.Flags = WIREGUARD_INTERFACE_HAS_LISTEN_PORT | WIREGUARD_INTERFACE_REPLACE_PEERS;
    Config.ListenPort = 51820;
    Result = SetConfiguration(Adapter, &Config, sizeof(Config));
    ok(Result, "WireGuardSetConfiguration failed with %lu\n", GetLastError());
    if (!Result)
        return;

    ZeroMemory(&Config, sizeof(Config));
    Result = GetConfiguration(Adapter, &Config, &Bytes);
    ok(Result, "WireGuardGetConfiguration failed with %lu\n", GetLastError());
    if (!Result)
        return;
    ok(Bytes == sizeof(Config), "Got %lu bytes, expected %Iu\n", Bytes, sizeof(Config));
    ok(Config.Flags & WIREGUARD_INTERFACE_HAS_LISTEN_PORT, "Listen port flag missing: %#x\n", Config.Flags);
    ok(Config.ListenPort == 51820, "Got listen port %u\n", Config.ListenPort);
    ok(Config.PeersCount == 0, "Got %lu peers\n", Config.PeersCount);
}

START_TEST(WireGuardLibrary)
{
    WCHAR SystemDirectory[MAX_PATH];
    WCHAR LibraryPath[MAX_PATH];
    UINT Chars;
    HMODULE Module;
    WIREGUARD_CREATE_ADAPTER_FUNC *CreateAdapter;
    WIREGUARD_CLOSE_ADAPTER_FUNC *CloseAdapter;
    WIREGUARD_DELETE_DRIVER_FUNC *DeleteDriver;
    WIREGUARD_ADAPTER_HANDLE Adapter;
    HRSRC InfResource;
    HGLOBAL InfMemory;
    const BYTE *InfData;

    Chars = GetSystemDirectoryW(SystemDirectory, ARRAYSIZE(SystemDirectory));
    ok(Chars != 0 && Chars < ARRAYSIZE(SystemDirectory), "GetSystemDirectoryW returned %u\n", Chars);
    if (!Chars || Chars >= ARRAYSIZE(SystemDirectory))
    {
        return;
    }
    if (FAILED(StringCchCopyW(LibraryPath, ARRAYSIZE(LibraryPath), SystemDirectory)) ||
        FAILED(StringCchCatW(LibraryPath, ARRAYSIZE(LibraryPath), L"\\wireguard.dll")))
    {
        skip("wireguard.dll path is too long\n");
        return;
    }
    Module = LoadLibraryW(LibraryPath);
    if (!Module)
    {
        DWORD Error = GetLastError();
        if (Error == ERROR_FILE_NOT_FOUND || Error == ERROR_MOD_NOT_FOUND)
            skip("wireguard.dll is not installed (error %lu)\n", Error);
        else
            ok(FALSE, "LoadLibraryW failed with %lu\n", Error);
        return;
    }
    ok(GetProcAddress(Module, "WireGuardGetRunningDriverVersion") != NULL,
       "WireGuardGetRunningDriverVersion is not exported\n");
    ok(FindResourceW(Module, L"wireguard.sys", MAKEINTRESOURCEW(10)) != NULL,
       "wireguard.sys driver resource is missing\n");
    ok(FindResourceW(Module, L"wireguard.inf", MAKEINTRESOURCEW(10)) != NULL,
       "wireguard.inf installer resource is missing\n");
    ok(FindResourceW(Module, L"wireguard.cat", MAKEINTRESOURCEW(10)) != NULL,
       "wireguard.cat catalog resource is missing\n");
    InfResource = FindResourceW(Module, L"wireguard.inf", MAKEINTRESOURCEW(10));
    InfMemory = InfResource ? LoadResource(Module, InfResource) : NULL;
    InfData = InfMemory ? LockResource(InfMemory) : NULL;
    ok(InfData != NULL, "wireguard.inf resource data is unavailable\n");
    CreateAdapter = (WIREGUARD_CREATE_ADAPTER_FUNC *)GetProcAddress(Module, "WireGuardCreateAdapter");
    CloseAdapter = (WIREGUARD_CLOSE_ADAPTER_FUNC *)GetProcAddress(Module, "WireGuardCloseAdapter");
    DeleteDriver = (WIREGUARD_DELETE_DRIVER_FUNC *)GetProcAddress(Module, "WireGuardDeleteDriver");
    ok(CreateAdapter != NULL, "WireGuardCreateAdapter is not exported\n");
    ok(CloseAdapter != NULL, "WireGuardCloseAdapter is not exported\n");
    ok(DeleteDriver != NULL, "WireGuardDeleteDriver is not exported\n");
    if (CreateAdapter && CloseAdapter && DeleteDriver)
    {
        Adapter = CreateAdapter(L"LiberNT WireGuard API test", L"WireGuard", NULL);
        if (!Adapter)
        {
            DWORD Error = GetLastError();
            ok(FALSE, "WireGuardCreateAdapter failed with %lu\n", Error);
        }
        else
        {
            TestConfiguration(Module, Adapter);
            TestTcpipBinding(Module, Adapter);
            CloseAdapter(Adapter);
            if (!DeleteDriver())
            {
                DWORD Error = GetLastError();
                ok(FALSE, "WireGuardDeleteDriver failed with %lu\n", Error);
            }
        }
    }
    ok(FreeLibrary(Module), "FreeLibrary failed with %lu\n", GetLastError());
}
