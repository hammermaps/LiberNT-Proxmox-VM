/*
 * PROJECT:     LiberNT WireGuard VPN provider
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     WireGuard profile parsing and tunnel lifecycle
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
extern "C"
{
#include <netioapi.h>
}
#include <strsafe.h>
#include <libernt/vpnmanager.h>
#include <libernt/vpndns.h>
#include <wireguard.h>
#include "dns_settings.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

typedef WIREGUARD_ADAPTER_HANDLE(WINAPI *WG_CREATE_ADAPTER)(LPCWSTR, LPCWSTR, const GUID *);
typedef WIREGUARD_ADAPTER_HANDLE(WINAPI *WG_OPEN_ADAPTER)(LPCWSTR);
typedef VOID(WINAPI *WG_CLOSE_ADAPTER)(WIREGUARD_ADAPTER_HANDLE);
typedef VOID(WINAPI *WG_GET_ADAPTER_LUID)(WIREGUARD_ADAPTER_HANDLE, NET_LUID *);
typedef BOOL(WINAPI *WG_SET_CONFIGURATION)(WIREGUARD_ADAPTER_HANDLE, const WIREGUARD_INTERFACE *, DWORD);
typedef BOOL(WINAPI *WG_SET_ADAPTER_STATE)(WIREGUARD_ADAPTER_HANDLE, WIREGUARD_ADAPTER_STATE);

struct WgAddress
{
    SOCKADDR_INET Address;
    BYTE Prefix;
};

struct WgPeer
{
    BYTE PublicKey[WIREGUARD_KEY_LENGTH];
    BYTE PresharedKey[WIREGUARD_KEY_LENGTH];
    bool HasPresharedKey;
    WORD Keepalive;
    SOCKADDR_INET Endpoint;
    bool HasEndpoint;
    std::vector<WIREGUARD_ALLOWED_IP> AllowedIps;
};

struct WgConfiguration
{
    BYTE PrivateKey[WIREGUARD_KEY_LENGTH];
    bool HasPrivateKey;
    WORD ListenPort;
    std::vector<WgAddress> Addresses;
    std::vector<std::string> DnsServers;
    std::vector<WgPeer> Peers;
};

struct WgTunnel
{
    GUID Id;
    GUID InterfaceId;
    NET_LUID Luid;
    WIREGUARD_ADAPTER_HANDLE Adapter;
    std::vector<MIB_UNICASTIPADDRESS_ROW> Addresses;
    std::vector<MIB_IPFORWARD_ROW2> Routes;
    PWSTR OriginalDnsServers[2];
    BOOL OriginalDnsPresent[2];
    bool HasOriginalDnsSettings;
    bool DnsPolicyPublished;
    LIBERNT_VPN_DNS_INTERFACE DnsPolicy;
};

static HMODULE ApiModule;
static HMODULE IpHlpModule;
static WG_CREATE_ADAPTER CreateAdapter;
static WG_OPEN_ADAPTER OpenAdapter;
static WG_CLOSE_ADAPTER CloseAdapter;
static WG_GET_ADAPTER_LUID GetAdapterLuid;
static WG_SET_CONFIGURATION SetConfiguration;
static WG_SET_ADAPTER_STATE SetAdapterState;
static WG_SET_DNS_SETTINGS_FN pSetInterfaceDnsSettings;
static std::vector<WgTunnel> Tunnels;

static std::string
Trim(const std::string &Text)
{
    const std::string::size_type First = Text.find_first_not_of(" \t\r\n");
    if (First == std::string::npos)
        return std::string();
    const std::string::size_type Last = Text.find_last_not_of(" \t\r\n");
    return Text.substr(First, Last - First + 1);
}

static bool
DecodeKey(const std::string &Text, BYTE Key[WIREGUARD_KEY_LENGTH])
{
    static const char Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    ULONG Accumulator = 0;
    ULONG Bits = 0;
    ULONG Written = 0;
    bool Padding = false;

    ZeroMemory(Key, WIREGUARD_KEY_LENGTH);
    for (char Character : Text)
    {
        if (Character == '=')
        {
            Padding = true;
            continue;
        }
        const char *Position = strchr(Alphabet, Character);
        if (!Position || Padding)
            return false;
        Accumulator = (Accumulator << 6) | (ULONG)(Position - Alphabet);
        Bits += 6;
        if (Bits >= 8)
        {
            Bits -= 8;
            if (Written >= WIREGUARD_KEY_LENGTH)
                return false;
            Key[Written++] = (BYTE)(Accumulator >> Bits);
        }
    }
    return Written == WIREGUARD_KEY_LENGTH && (Bits == 0 || (Accumulator & ((1U << Bits) - 1)) == 0);
}

static bool
ParseIpPrefix(const std::string &Text, WIREGUARD_ALLOWED_IP *AllowedIp, WgAddress *LocalAddress)
{
    const std::string::size_type Slash = Text.find('/');
    const std::string Host = Text.substr(0, Slash);
    const std::string PrefixText = Slash == std::string::npos ? std::string() : Text.substr(Slash + 1);
    char *End = NULL;
    unsigned long Prefix = 0;
    SOCKADDR_INET Address;

    ZeroMemory(&Address, sizeof(Address));
    if (InetPtonA(AF_INET, Host.c_str(), &Address.Ipv4.sin_addr) == 1)
    {
        Address.Ipv4.sin_family = AF_INET;
        Prefix = PrefixText.empty() ? 32 : strtoul(PrefixText.c_str(), &End, 10);
        if ((!PrefixText.empty() && (!End || *End)) || Prefix > 32)
            return false;
        if (AllowedIp)
        {
            AllowedIp->AddressFamily = AF_INET;
            AllowedIp->Cidr = (BYTE)Prefix;
            AllowedIp->Address.V4 = Address.Ipv4.sin_addr;
        }
        if (LocalAddress)
        {
            LocalAddress->Address = Address;
            LocalAddress->Prefix = (BYTE)Prefix;
        }
        return true;
    }
    if (InetPtonA(AF_INET6, Host.c_str(), &Address.Ipv6.sin6_addr) == 1)
    {
        Address.Ipv6.sin6_family = AF_INET6;
        Prefix = PrefixText.empty() ? 128 : strtoul(PrefixText.c_str(), &End, 10);
        if ((!PrefixText.empty() && (!End || *End)) || Prefix > 128)
            return false;
        if (AllowedIp)
        {
            AllowedIp->AddressFamily = AF_INET6;
            AllowedIp->Cidr = (BYTE)Prefix;
            AllowedIp->Address.V6 = Address.Ipv6.sin6_addr;
        }
        if (LocalAddress)
        {
            LocalAddress->Address = Address;
            LocalAddress->Prefix = (BYTE)Prefix;
        }
        return true;
    }
    return false;
}

static bool
ParseEndpoint(const std::string &Text, SOCKADDR_INET *Endpoint)
{
    std::string Host;
    std::string Port;
    if (Text.empty())
        return false;
    if (Text[0] == '[')
    {
        const std::string::size_type Close = Text.find(']');
        if (Close == std::string::npos || Close + 1 >= Text.size() || Text[Close + 1] != ':')
            return false;
        Host = Text.substr(1, Close - 1);
        Port = Text.substr(Close + 2);
    }
    else
    {
        const std::string::size_type Colon = Text.rfind(':');
        if (Colon == std::string::npos)
            return false;
        Host = Text.substr(0, Colon);
        Port = Text.substr(Colon + 1);
        if (Host.find(':') != std::string::npos)
            return false;
    }
    char *End = NULL;
    const unsigned long PortNumber = strtoul(Port.c_str(), &End, 10);
    if (Host.empty() || !End || *End || PortNumber == 0 || PortNumber > 65535)
        return false;
    WCHAR WideHost[256];
    WCHAR WidePort[8];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, Host.c_str(), -1,
                             WideHost, ARRAYSIZE(WideHost)) ||
        FAILED(StringCchPrintfW(WidePort, ARRAYSIZE(WidePort), L"%lu", PortNumber)))
        return false;
    ADDRINFOW Hints;
    PADDRINFOW Results = NULL;
    ZeroMemory(&Hints, sizeof(Hints));
    Hints.ai_family = AF_UNSPEC;
    Hints.ai_socktype = SOCK_DGRAM;
    Hints.ai_protocol = IPPROTO_UDP;
    Hints.ai_flags = AI_NUMERICHOST;
    if (GetAddrInfoW(WideHost, WidePort, &Hints, &Results) != 0 || !Results)
    {
        if (DnsIntResolveVpnEndpoint(WideHost, Endpoint) != ERROR_SUCCESS)
            return false;
        if (Endpoint->si_family == AF_INET)
            Endpoint->Ipv4.sin_port = htons((USHORT)PortNumber);
        else
            Endpoint->Ipv6.sin6_port = htons((USHORT)PortNumber);
        return true;
    }
    ZeroMemory(Endpoint, sizeof(*Endpoint));
    if (Results->ai_family == AF_INET && Results->ai_addrlen >= sizeof(SOCKADDR_IN))
    {
        Endpoint->Ipv4.sin_family = AF_INET;
        Endpoint->Ipv4.sin_port = ((SOCKADDR_IN *)Results->ai_addr)->sin_port;
        Endpoint->Ipv4.sin_addr = ((SOCKADDR_IN *)Results->ai_addr)->sin_addr;
    }
    else if (Results->ai_family == AF_INET6 && Results->ai_addrlen >= sizeof(SOCKADDR_IN6))
    {
        Endpoint->Ipv6 = *(SOCKADDR_IN6 *)Results->ai_addr;
    }
    else
    {
        FreeAddrInfoW(Results);
        return false;
    }
    FreeAddrInfoW(Results);
    return true;
}

static bool
ParseConfiguration(const BYTE *Data, ULONG Bytes, WgConfiguration *Configuration)
{
    if (!Data || !Bytes || Bytes > LIBERNT_VPN_MAX_CONFIGURATION_BYTES ||
        memchr(Data, 0, Bytes) != NULL)
        return false;
    std::string Text((const char *)Data, Bytes);
    if (Text.size() >= 3 && (BYTE)Text[0] == 0xef && (BYTE)Text[1] == 0xbb && (BYTE)Text[2] == 0xbf)
        Text.erase(0, 3);
    ZeroMemory(Configuration->PrivateKey, sizeof(Configuration->PrivateKey));
    WgPeer *Peer = NULL;
    ULONG PeersCount = 0;
    std::string::size_type Start = 0;
    while (Start <= Text.size())
    {
        const std::string::size_type EndLine = Text.find('\n', Start);
        std::string Line = Trim(Text.substr(Start, EndLine == std::string::npos ? EndLine : EndLine - Start));
        Start = EndLine == std::string::npos ? Text.size() + 1 : EndLine + 1;
        if (Line.empty() || Line[0] == '#' || Line[0] == ';')
            continue;
        if (Line[0] == '[' && Line[Line.size() - 1] == ']')
        {
            const std::string Section = Line.substr(1, Line.size() - 2);
            if (_stricmp(Section.c_str(), "Interface") == 0)
            {
                if (Peer)
                    return false;
                Peer = NULL;
            }
            else if (_stricmp(Section.c_str(), "Peer") == 0)
            {
                if (Configuration->Peers.size() >= 64)
                    return false;
                Configuration->Peers.push_back(WgPeer());
                Peer = &Configuration->Peers.back();
                ZeroMemory(Peer->PublicKey, sizeof(Peer->PublicKey));
                ZeroMemory(Peer->PresharedKey, sizeof(Peer->PresharedKey));
                Peer->HasPresharedKey = false;
                Peer->Keepalive = 0;
                Peer->HasEndpoint = false;
                PeersCount++;
            }
            else
                return false;
            continue;
        }
        const std::string::size_type Equals = Line.find('=');
        if (Equals == std::string::npos)
            return false;
        const std::string Key = Trim(Line.substr(0, Equals));
        const std::string Value = Trim(Line.substr(Equals + 1));
        if (!Peer)
        {
            if (_stricmp(Key.c_str(), "PrivateKey") == 0)
            {
                if (!DecodeKey(Value, Configuration->PrivateKey))
                    return false;
                Configuration->HasPrivateKey = true;
            }
            else if (_stricmp(Key.c_str(), "ListenPort") == 0)
            {
                char *End = NULL;
                const unsigned long Port = strtoul(Value.c_str(), &End, 10);
                if (!End || *End || Port > 65535)
                    return false;
                Configuration->ListenPort = (WORD)Port;
            }
            else if (_stricmp(Key.c_str(), "Address") == 0)
            {
                std::string::size_type Pos = 0;
                while (Pos <= Value.size())
                {
                    const std::string::size_type Comma = Value.find(',', Pos);
                    const std::string Item = Trim(Value.substr(Pos, Comma == std::string::npos ? Comma : Comma - Pos));
                    WgAddress Address;
                    if (!ParseIpPrefix(Item, NULL, &Address))
                        return false;
                    Configuration->Addresses.push_back(Address);
                    Pos = Comma == std::string::npos ? Value.size() + 1 : Comma + 1;
                }
            }
            else if (_stricmp(Key.c_str(), "DNS") == 0)
            {
                std::string::size_type Pos = 0;
                while (Pos <= Value.size())
                {
                    const std::string::size_type Comma = Value.find(',', Pos);
                    const std::string Server = Trim(Value.substr(Pos, Comma == std::string::npos ? Comma : Comma - Pos));
                    WIREGUARD_ALLOWED_IP Check;
                    if (Configuration->DnsServers.size() >= LIBERNT_VPN_DNS_MAX_SERVERS ||
                        Server.empty() || !ParseIpPrefix(Server, &Check, NULL) || Server.find('/') != std::string::npos)
                        return false;
                    Configuration->DnsServers.push_back(Server);
                    Pos = Comma == std::string::npos ? Value.size() + 1 : Comma + 1;
                }
            }
        }
        else
        {
            if (_stricmp(Key.c_str(), "PublicKey") == 0)
            {
                if (!DecodeKey(Value, Peer->PublicKey))
                    return false;
            }
            else if (_stricmp(Key.c_str(), "PresharedKey") == 0)
            {
                if (!DecodeKey(Value, Peer->PresharedKey))
                    return false;
                Peer->HasPresharedKey = true;
            }
            else if (_stricmp(Key.c_str(), "Endpoint") == 0)
            {
                if (!ParseEndpoint(Value, &Peer->Endpoint))
                    return false;
                Peer->HasEndpoint = true;
            }
            else if (_stricmp(Key.c_str(), "AllowedIPs") == 0)
            {
                std::string::size_type Pos = 0;
                while (Pos <= Value.size())
                {
                    const std::string::size_type Comma = Value.find(',', Pos);
                    const std::string Item = Trim(Value.substr(Pos, Comma == std::string::npos ? Comma : Comma - Pos));
                    WIREGUARD_ALLOWED_IP AllowedIp;
                    ZeroMemory(&AllowedIp, sizeof(AllowedIp));
                    if (Peer->AllowedIps.size() >= 256 || !ParseIpPrefix(Item, &AllowedIp, NULL))
                        return false;
                    Peer->AllowedIps.push_back(AllowedIp);
                    Pos = Comma == std::string::npos ? Value.size() + 1 : Comma + 1;
                }
            }
            else if (_stricmp(Key.c_str(), "PersistentKeepalive") == 0)
            {
                char *End = NULL;
                const unsigned long Seconds = strtoul(Value.c_str(), &End, 10);
                if (!End || *End || Seconds > 65535)
                    return false;
                Peer->Keepalive = (WORD)Seconds;
            }
        }
    }
    if (!Configuration->HasPrivateKey || Configuration->Peers.empty() || PeersCount == 0)
        return false;
    for (const WgPeer &Item : Configuration->Peers)
    {
        BYTE KeyOr = 0;
        for (BYTE Value : Item.PublicKey)
            KeyOr |= Value;
        if (KeyOr == 0 || (!Item.HasEndpoint) || Item.AllowedIps.empty())
            return false;
    }
    return true;
}

static SOCKADDR_INET
ZeroAddress(ADDRESS_FAMILY Family)
{
    SOCKADDR_INET Address;
    ZeroMemory(&Address, sizeof(Address));
    Address.si_family = Family;
    return Address;
}

static VOID
MaskPrefix(SOCKADDR_INET *Address, BYTE Prefix)
{
    BYTE *Bytes;
    const ULONG AddressBytes = Address->si_family == AF_INET ? 4 : 16;
    if (Address->si_family == AF_INET)
        Bytes = (BYTE *)&Address->Ipv4.sin_addr;
    else
        Bytes = (BYTE *)&Address->Ipv6.sin6_addr;
    for (ULONG Index = 0; Index < AddressBytes; Index++)
    {
        const BYTE Mask = Prefix >= 8 ? 0xff : (BYTE)(0xff << (8 - Prefix));
        Bytes[Index] &= Mask;
        Prefix = Prefix > 8 ? Prefix - 8 : 0;
    }
}

static bool
AddRoute(WgTunnel *Tunnel, const SOCKADDR_INET *Destination, BYTE Prefix,
         const NET_LUID *Luid, const SOCKADDR_INET *NextHop)
{
    MIB_IPFORWARD_ROW2 Row;
    InitializeIpForwardEntry(&Row);
    Row.InterfaceLuid = *Luid;
    Row.DestinationPrefix.Prefix = *Destination;
    MaskPrefix(&Row.DestinationPrefix.Prefix, Prefix);
    Row.DestinationPrefix.PrefixLength = Prefix;
    Row.NextHop = *NextHop;
    Row.Protocol = MIB_IPPROTO_NETMGMT;
    Row.Metric = 0;
    Row.Immortal = TRUE;
    Row.Origin = NlroManual;
    if (CreateIpForwardEntry2(&Row) != NO_ERROR)
        return false;
    Tunnel->Routes.push_back(Row);
    return true;
}

static bool
AddTunnelAddresses(WgTunnel *Tunnel, const WgConfiguration &Configuration)
{
    for (const WgAddress &Address : Configuration.Addresses)
    {
        MIB_UNICASTIPADDRESS_ROW Row;
        InitializeUnicastIpAddressEntry(&Row);
        Row.InterfaceLuid = Tunnel->Luid;
        Row.Address = Address.Address;
        Row.OnLinkPrefixLength = Address.Prefix;
        if (CreateUnicastIpAddressEntry(&Row) != NO_ERROR)
            return false;
        Tunnel->Addresses.push_back(Row);
    }
    return true;
}

static bool
SetTunnelDns(const GUID *Interface, const std::vector<std::string> &Servers, BOOL Clear)
{
    std::string V4;
    std::string V6;
    WCHAR WideV4[1024];
    WCHAR WideV6[1024];

    for (const std::string &Server : Servers)
    {
        WIREGUARD_ALLOWED_IP Parsed;
        if (!ParseIpPrefix(Server, &Parsed, NULL))
            return false;
        if (Parsed.AddressFamily == AF_INET)
        {
            if (!V4.empty()) V4 += ',';
            V4 += Server;
        }
        else
        {
            if (!V6.empty()) V6 += ',';
            V6 += Server;
        }
    }
    if (Clear)
    {
        V4.clear();
        V6.clear();
    }
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, V4.c_str(), -1, WideV4, ARRAYSIZE(WideV4)) ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, V6.c_str(), -1, WideV6, ARRAYSIZE(WideV6)))
        return false;
    return WgApplyDnsSettings(*Interface, WideV4, WideV6, pSetInterfaceDnsSettings);
}

static DWORD
FormatTunnelInterfaceGuid(const GUID *Interface, PWSTR GuidText, SIZE_T GuidChars)
{
    HRESULT Result = StringCchPrintfW(GuidText, GuidChars,
                                      L"{%08lX-%04hX-%04hX-%02hhX%02hhX-%02hhX%02hhX%02hhX%02hhX%02hhX%02hhX}",
                                      Interface->Data1, Interface->Data2, Interface->Data3,
                                      Interface->Data4[0], Interface->Data4[1], Interface->Data4[2],
                                      Interface->Data4[3], Interface->Data4[4], Interface->Data4[5],
                                      Interface->Data4[6], Interface->Data4[7]);
    return SUCCEEDED(Result) ? ERROR_SUCCESS : ERROR_INSUFFICIENT_BUFFER;
}

static DWORD
CaptureTunnelDns(WgTunnel *Tunnel)
{
    static const PCWSTR RegistryRoots[] = {
        L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces\\",
        L"SYSTEM\\CurrentControlSet\\Services\\Tcpip6\\Parameters\\Interfaces\\"
    };
    WCHAR GuidText[40];
    DWORD Error = ERROR_SUCCESS;

    ZeroMemory(Tunnel->OriginalDnsServers, sizeof(Tunnel->OriginalDnsServers));
    ZeroMemory(Tunnel->OriginalDnsPresent, sizeof(Tunnel->OriginalDnsPresent));
    if (FormatTunnelInterfaceGuid(&Tunnel->InterfaceId, GuidText, ARRAYSIZE(GuidText)) != ERROR_SUCCESS)
        return ERROR_INSUFFICIENT_BUFFER;
    for (ULONG Family = 0; Family < ARRAYSIZE(RegistryRoots); Family++)
    {
        WCHAR Path[192];
        HKEY Key;
        DWORD Type;
        DWORD Bytes = 0;
        if (FAILED(StringCchPrintfW(Path, ARRAYSIZE(Path), L"%s%s", RegistryRoots[Family], GuidText)))
        {
            Error = ERROR_INSUFFICIENT_BUFFER;
            goto Failure;
        }
        Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, Path, 0, KEY_QUERY_VALUE, &Key);
        if (Error == ERROR_FILE_NOT_FOUND)
        {
            Error = ERROR_SUCCESS;
            continue;
        }
        if (Error != ERROR_SUCCESS)
            goto Failure;
        Error = RegQueryValueExW(Key, L"NameServer", NULL, &Type, NULL, &Bytes);
        if (Error == ERROR_FILE_NOT_FOUND)
        {
            RegCloseKey(Key);
            Error = ERROR_SUCCESS;
            continue;
        }
        if (Error != ERROR_SUCCESS || Type != REG_SZ || Bytes < sizeof(WCHAR) || (Bytes % sizeof(WCHAR)))
        {
            RegCloseKey(Key);
            Error = Error == ERROR_SUCCESS ? ERROR_INVALID_DATA : Error;
            goto Failure;
        }
        Tunnel->OriginalDnsServers[Family] = (PWSTR)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                                               Bytes + sizeof(WCHAR));
        if (!Tunnel->OriginalDnsServers[Family])
        {
            RegCloseKey(Key);
            Error = ERROR_NOT_ENOUGH_MEMORY;
            goto Failure;
        }
        Error = RegQueryValueExW(Key, L"NameServer", NULL, &Type,
                                 (BYTE *)Tunnel->OriginalDnsServers[Family], &Bytes);
        RegCloseKey(Key);
        if (Error != ERROR_SUCCESS || Type != REG_SZ ||
            Tunnel->OriginalDnsServers[Family][Bytes / sizeof(WCHAR) - 1] != UNICODE_NULL)
        {
            Error = Error == ERROR_SUCCESS ? ERROR_INVALID_DATA : Error;
            goto Failure;
        }
        Tunnel->OriginalDnsPresent[Family] = TRUE;
    }
    Tunnel->HasOriginalDnsSettings = true;
    return ERROR_SUCCESS;

Failure:
    for (ULONG Family = 0; Family < ARRAYSIZE(Tunnel->OriginalDnsServers); Family++)
    {
        if (Tunnel->OriginalDnsServers[Family])
        {
            SecureZeroMemory(Tunnel->OriginalDnsServers[Family],
                             (lstrlenW(Tunnel->OriginalDnsServers[Family]) + 1) * sizeof(WCHAR));
            HeapFree(GetProcessHeap(), 0, Tunnel->OriginalDnsServers[Family]);
            Tunnel->OriginalDnsServers[Family] = NULL;
        }
    }
    ZeroMemory(Tunnel->OriginalDnsPresent, sizeof(Tunnel->OriginalDnsPresent));
    return Error;
}

static DWORD
RestoreTunnelDns(WgTunnel *Tunnel)
{
    for (ULONG Family = 0; Family < ARRAYSIZE(Tunnel->OriginalDnsServers); Family++)
    {
        DNS_INTERFACE_SETTINGS Settings;
        WCHAR EmptyServers[] = L"";
        NETIO_STATUS Status;

        ZeroMemory(&Settings, sizeof(Settings));
        Settings.Version = DNS_INTERFACE_SETTINGS_VERSION1;
        Settings.Flags = DNS_SETTING_NAMESERVER | (Family ? DNS_SETTING_IPV6 : 0);
        Settings.NameServer = Tunnel->OriginalDnsPresent[Family] ? Tunnel->OriginalDnsServers[Family] : EmptyServers;
        Status = pSetInterfaceDnsSettings(Tunnel->InterfaceId, &Settings);
        if (Status != NO_ERROR)
            return Status;
    }
    for (ULONG Family = 0; Family < ARRAYSIZE(Tunnel->OriginalDnsServers); Family++)
    {
        if (Tunnel->OriginalDnsServers[Family])
        {
            SecureZeroMemory(Tunnel->OriginalDnsServers[Family],
                             (lstrlenW(Tunnel->OriginalDnsServers[Family]) + 1) * sizeof(WCHAR));
            HeapFree(GetProcessHeap(), 0, Tunnel->OriginalDnsServers[Family]);
            Tunnel->OriginalDnsServers[Family] = NULL;
        }
    }
    Tunnel->HasOriginalDnsSettings = false;
    return ERROR_SUCCESS;
}

static DWORD
PublishTunnelDnsPolicy(const WgTunnel *Add, const WgTunnel *Remove)
{
    const SIZE_T Capacity = Tunnels.size() + (Add != NULL);
    PLIBERNT_VPN_DNS_INTERFACE Interfaces;
    ULONG Count = 0;
    HKEY Key;
    DWORD Error;

    if (Capacity > LIBERNT_VPN_DNS_MAX_INTERFACES)
        return ERROR_TOO_MANY_NAMES;
    Interfaces = (PLIBERNT_VPN_DNS_INTERFACE)HeapAlloc(GetProcessHeap(), 0, Capacity * sizeof(*Interfaces));
    if (!Interfaces)
        return ERROR_NOT_ENOUGH_MEMORY;
    for (const WgTunnel &Tunnel : Tunnels)
    {
        if (&Tunnel != Remove && Tunnel.DnsPolicyPublished)
            Interfaces[Count++] = Tunnel.DnsPolicy;
    }
    if (Add)
        Interfaces[Count++] = Add->DnsPolicy;

    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, LIBERNT_VPN_DNS_KEY, 0, KEY_SET_VALUE, &Key);
    if (Error == ERROR_SUCCESS)
    {
        if (Count)
            Error = RegSetValueExW(Key, LIBERNT_VPN_DNS_VALUE, 0, REG_BINARY,
                                   (const BYTE *)Interfaces, Count * sizeof(*Interfaces));
        else
        {
            Error = RegDeleteValueW(Key, LIBERNT_VPN_DNS_VALUE);
            if (Error == ERROR_FILE_NOT_FOUND)
                Error = ERROR_SUCCESS;
        }
        RegCloseKey(Key);
    }
    HeapFree(GetProcessHeap(), 0, Interfaces);
    return Error;
}

static DWORD
RollbackTunnel(WgTunnel *Tunnel)
{
    if (Tunnel->HasOriginalDnsSettings)
    {
        DWORD Error = RestoreTunnelDns(Tunnel);
        if (Error != ERROR_SUCCESS)
            return Error;
    }
    if (Tunnel->Adapter)
        SetAdapterState(Tunnel->Adapter, WIREGUARD_ADAPTER_STATE_DOWN);
    for (auto It = Tunnel->Routes.rbegin(); It != Tunnel->Routes.rend(); ++It)
        DeleteIpForwardEntry2(&*It);
    for (auto It = Tunnel->Addresses.rbegin(); It != Tunnel->Addresses.rend(); ++It)
        DeleteUnicastIpAddressEntry(&*It);
    if (Tunnel->Adapter)
        CloseAdapter(Tunnel->Adapter);
    Tunnel->Adapter = NULL;
    Tunnel->Routes.clear();
    Tunnel->Addresses.clear();
    if (Tunnel->DnsPolicyPublished)
    {
        DWORD Error = PublishTunnelDnsPolicy(NULL, Tunnel);
        if (Error != ERROR_SUCCESS)
            return Error;
        Tunnel->DnsPolicyPublished = false;
    }
    SecureZeroMemory(&Tunnel->Id, sizeof(Tunnel->Id));
    SecureZeroMemory(&Tunnel->Luid, sizeof(Tunnel->Luid));
    return ERROR_SUCCESS;
}

static DWORD WINAPI
ProviderInitialize(VOID)
{
    WCHAR SystemDirectory[MAX_PATH];
    WCHAR ApiPath[MAX_PATH];
    WCHAR IpHlpPath[MAX_PATH];
    DWORD Chars = GetSystemDirectoryW(SystemDirectory, ARRAYSIZE(SystemDirectory));

    if (!Chars || Chars >= ARRAYSIZE(SystemDirectory) ||
        FAILED(StringCchPrintfW(ApiPath, ARRAYSIZE(ApiPath), L"%s\\wireguard.dll", SystemDirectory)) ||
        FAILED(StringCchPrintfW(IpHlpPath, ARRAYSIZE(IpHlpPath), L"%s\\iphlpapi.dll", SystemDirectory)))
        return ERROR_INSUFFICIENT_BUFFER;
    ApiModule = LoadLibraryW(ApiPath);
    IpHlpModule = LoadLibraryW(IpHlpPath);
    if (!ApiModule || !IpHlpModule)
    {
        DWORD Error = GetLastError();
        if (ApiModule)
            FreeLibrary(ApiModule);
        if (IpHlpModule)
            FreeLibrary(IpHlpModule);
        ApiModule = IpHlpModule = NULL;
        return Error;
    }
    CreateAdapter = (WG_CREATE_ADAPTER)GetProcAddress(ApiModule, "WireGuardCreateAdapter");
    OpenAdapter = (WG_OPEN_ADAPTER)GetProcAddress(ApiModule, "WireGuardOpenAdapter");
    CloseAdapter = (WG_CLOSE_ADAPTER)GetProcAddress(ApiModule, "WireGuardCloseAdapter");
    GetAdapterLuid = (WG_GET_ADAPTER_LUID)GetProcAddress(ApiModule, "WireGuardGetAdapterLUID");
    SetConfiguration = (WG_SET_CONFIGURATION)GetProcAddress(ApiModule, "WireGuardSetConfiguration");
    SetAdapterState = (WG_SET_ADAPTER_STATE)GetProcAddress(ApiModule, "WireGuardSetAdapterState");
    pSetInterfaceDnsSettings = (WG_SET_DNS_SETTINGS_FN)GetProcAddress(IpHlpModule, "SetInterfaceDnsSettings");
    if (!CreateAdapter || !OpenAdapter || !CloseAdapter || !GetAdapterLuid ||
        !SetConfiguration || !SetAdapterState)
    {
        FreeLibrary(ApiModule);
        FreeLibrary(IpHlpModule);
        ApiModule = IpHlpModule = NULL;
        return ERROR_PROC_NOT_FOUND;
    }
    WSADATA Data;
    int WsaError = WSAStartup(MAKEWORD(2, 2), &Data);
    if (WsaError != 0)
    {
        FreeLibrary(ApiModule);
        FreeLibrary(IpHlpModule);
        ApiModule = IpHlpModule = NULL;
        return (DWORD)WsaError;
    }
    return ERROR_SUCCESS;
}

static VOID WINAPI
ProviderShutdown(VOID)
{
    while (!Tunnels.empty())
    {
        WgTunnel *Tunnel = &Tunnels.back();
        if (RollbackTunnel(Tunnel) != ERROR_SUCCESS)
            break;
        Tunnels.pop_back();
    }
    if (ApiModule)
        FreeLibrary(ApiModule);
    if (IpHlpModule)
        FreeLibrary(IpHlpModule);
    ApiModule = IpHlpModule = NULL;
    WSACleanup();
}

static DWORD WINAPI
ProviderConnect(const LIBERNT_VPN_PROFILE *Profile, const BYTE *Data, ULONG Bytes)
{
    WgConfiguration Configuration;
    WgTunnel Tunnel;
    WIREGUARD_INTERFACE *Interface;
    BYTE *Buffer = NULL;
    SIZE_T BufferBytes = sizeof(WIREGUARD_INTERFACE);
    BYTE *Cursor;
    DWORD Error = ERROR_INVALID_DATA;

    Configuration = WgConfiguration();
    Tunnel = WgTunnel();
    if (!Profile || Profile->Size != sizeof(*Profile) || !Data || !Bytes)
        return ERROR_INVALID_PARAMETER;
    if (Tunnels.size() == LIBERNT_VPN_DNS_MAX_INTERFACES)
        return ERROR_TOO_MANY_NAMES;
    for (const WgTunnel &Existing : Tunnels)
    {
        if (IsEqualGUID(Existing.Id, Profile->Id))
            return ERROR_ALREADY_EXISTS;
    }
    Tunnels.reserve(Tunnels.size() + 1);
    if (!ParseConfiguration(Data, Bytes, &Configuration))
        goto Exit;
    if (!Configuration.DnsServers.empty() && !pSetInterfaceDnsSettings)
    {
        Error = ERROR_PROC_NOT_FOUND;
        goto Exit;
    }
    for (const WgPeer &Peer : Configuration.Peers)
        BufferBytes += sizeof(WIREGUARD_PEER) + Peer.AllowedIps.size() * sizeof(WIREGUARD_ALLOWED_IP);
    Buffer = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, BufferBytes);
    if (!Buffer)
    {
        Error = ERROR_NOT_ENOUGH_MEMORY;
        goto Exit;
    }
    Interface = (WIREGUARD_INTERFACE *)Buffer;
    Interface->Flags = (WIREGUARD_INTERFACE_FLAG)(WIREGUARD_INTERFACE_HAS_PRIVATE_KEY |
                                                   WIREGUARD_INTERFACE_REPLACE_PEERS |
                                                   (Configuration.ListenPort ? WIREGUARD_INTERFACE_HAS_LISTEN_PORT : 0));
    Interface->ListenPort = Configuration.ListenPort;
    CopyMemory(Interface->PrivateKey, Configuration.PrivateKey, sizeof(Interface->PrivateKey));
    Interface->PeersCount = (DWORD)Configuration.Peers.size();
    Cursor = Buffer + sizeof(*Interface);
    for (const WgPeer &Peer : Configuration.Peers)
    {
        WIREGUARD_PEER *PeerConfig = (WIREGUARD_PEER *)Cursor;
        PeerConfig->Flags = (WIREGUARD_PEER_FLAG)(WIREGUARD_PEER_HAS_PUBLIC_KEY |
                                                  WIREGUARD_PEER_REPLACE_ALLOWED_IPS |
                                                  (Peer.HasPresharedKey ? WIREGUARD_PEER_HAS_PRESHARED_KEY : 0) |
                                                  (Peer.Keepalive ? WIREGUARD_PEER_HAS_PERSISTENT_KEEPALIVE : 0) |
                                                  (Peer.HasEndpoint ? WIREGUARD_PEER_HAS_ENDPOINT : 0));
        CopyMemory(PeerConfig->PublicKey, Peer.PublicKey, sizeof(PeerConfig->PublicKey));
        if (Peer.HasPresharedKey)
            CopyMemory(PeerConfig->PresharedKey, Peer.PresharedKey, sizeof(PeerConfig->PresharedKey));
        PeerConfig->PersistentKeepalive = Peer.Keepalive;
        PeerConfig->Endpoint = Peer.Endpoint;
        PeerConfig->AllowedIPsCount = (DWORD)Peer.AllowedIps.size();
        Cursor += sizeof(*PeerConfig);
        if (!Peer.AllowedIps.empty())
        {
            CopyMemory(Cursor, Peer.AllowedIps.data(), Peer.AllowedIps.size() * sizeof(WIREGUARD_ALLOWED_IP));
            Cursor += Peer.AllowedIps.size() * sizeof(WIREGUARD_ALLOWED_IP);
        }
    }
    if (Cursor != Buffer + BufferBytes)
    {
        Error = ERROR_INVALID_DATA;
        goto Exit;
    }
    Tunnel.Id = Profile->Id;
    Tunnel.Adapter = OpenAdapter(Profile->Name);
    if (!Tunnel.Adapter)
        Tunnel.Adapter = CreateAdapter(Profile->Name, L"WireGuard", &Profile->Id);
    if (!Tunnel.Adapter)
    {
        Error = GetLastError();
        goto Exit;
    }
    GetAdapterLuid(Tunnel.Adapter, &Tunnel.Luid);
    Tunnel.DnsPolicy.Luid = Tunnel.Luid.Value;
    if (!Tunnel.DnsPolicy.Luid)
    {
        Error = ERROR_NOT_FOUND;
        goto Rollback;
    }
    if (!Configuration.DnsServers.empty())
    {
        Error = ConvertInterfaceLuidToGuid(&Tunnel.Luid, &Tunnel.InterfaceId);
        if (Error != ERROR_SUCCESS || (Error = CaptureTunnelDns(&Tunnel)) != ERROR_SUCCESS)
            goto Rollback;
        for (const std::string &Server : Configuration.DnsServers)
        {
            WgAddress Address;

            if (!ParseIpPrefix(Server, NULL, &Address))
            {
                Error = ERROR_INVALID_DATA;
                goto Rollback;
            }
            Tunnel.DnsPolicy.Servers[Tunnel.DnsPolicy.ServerCount++] = Address.Address;
        }
    }
    for (const WgPeer &Peer : Configuration.Peers)
    {
        MIB_IPFORWARD_ROW2 BestRoute;
        SOCKADDR_INET Source;
        SOCKADDR_INET Destination = ZeroAddress(Peer.Endpoint.si_family);
        const BYTE Prefix = Peer.Endpoint.si_family == AF_INET ? 32 : 128;
        if (Peer.Endpoint.si_family == AF_INET)
            Destination.Ipv4.sin_addr = Peer.Endpoint.Ipv4.sin_addr;
        else
            Destination.Ipv6.sin6_addr = Peer.Endpoint.Ipv6.sin6_addr;
        if (GetBestRoute2(NULL, 0, NULL, &Peer.Endpoint, 0, &BestRoute, &Source) != NO_ERROR ||
            !AddRoute(&Tunnel, &Destination, Prefix, &BestRoute.InterfaceLuid, &BestRoute.NextHop))
        {
            Error = ERROR_NETWORK_UNREACHABLE;
            goto Rollback;
        }
    }
    if (!SetConfiguration(Tunnel.Adapter, Interface, (DWORD)BufferBytes))
    {
        Error = GetLastError();
        goto Rollback;
    }
    if (!AddTunnelAddresses(&Tunnel, Configuration))
    {
        Error = GetLastError() ? GetLastError() : ERROR_INVALID_PARAMETER;
        goto Rollback;
    }
    if (!SetAdapterState(Tunnel.Adapter, WIREGUARD_ADAPTER_STATE_UP))
    {
        Error = GetLastError();
        goto Rollback;
    }
    for (const WgPeer &Peer : Configuration.Peers)
    {
        for (const WIREGUARD_ALLOWED_IP &AllowedIp : Peer.AllowedIps)
        {
            SOCKADDR_INET Destination = ZeroAddress(AllowedIp.AddressFamily);
            if (AllowedIp.AddressFamily == AF_INET)
                Destination.Ipv4.sin_addr = AllowedIp.Address.V4;
            else
                Destination.Ipv6.sin6_addr = AllowedIp.Address.V6;
            const SOCKADDR_INET NextHop = ZeroAddress(AllowedIp.AddressFamily);
            if (!AddRoute(&Tunnel, &Destination, AllowedIp.Cidr, &Tunnel.Luid, &NextHop))
            {
                Error = GetLastError() ? GetLastError() : ERROR_INVALID_PARAMETER;
                goto Rollback;
            }
        }
    }
    if (!Configuration.DnsServers.empty() && !SetTunnelDns(&Tunnel.InterfaceId, Configuration.DnsServers, FALSE))
    {
        Error = GetLastError() ? GetLastError() : ERROR_CALL_NOT_IMPLEMENTED;
        goto Rollback;
    }
    Error = PublishTunnelDnsPolicy(&Tunnel, NULL);
    if (Error != ERROR_SUCCESS)
        goto Rollback;
    Tunnel.DnsPolicyPublished = true;
    Tunnels.push_back(std::move(Tunnel));
    Tunnel.Adapter = NULL;
    Tunnel.Routes.clear();
    Tunnel.Addresses.clear();
    Tunnel.HasOriginalDnsSettings = false;
    ZeroMemory(Tunnel.OriginalDnsServers, sizeof(Tunnel.OriginalDnsServers));
    ZeroMemory(Tunnel.OriginalDnsPresent, sizeof(Tunnel.OriginalDnsPresent));
    Error = ERROR_SUCCESS;
    goto Exit;

Rollback:
    {
        DWORD RollbackError = RollbackTunnel(&Tunnel);
        if (RollbackError != ERROR_SUCCESS)
        {
            Tunnels.push_back(std::move(Tunnel));
            Tunnel.Adapter = NULL;
            ZeroMemory(Tunnel.OriginalDnsServers, sizeof(Tunnel.OriginalDnsServers));
            Error = RollbackError;
        }
    }
Exit:
    if (Buffer)
    {
        SecureZeroMemory(Buffer, BufferBytes);
        HeapFree(GetProcessHeap(), 0, Buffer);
    }
    SecureZeroMemory(Configuration.PrivateKey, sizeof(Configuration.PrivateKey));
    for (WgPeer &Peer : Configuration.Peers)
    {
        SecureZeroMemory(Peer.PublicKey, sizeof(Peer.PublicKey));
        SecureZeroMemory(Peer.PresharedKey, sizeof(Peer.PresharedKey));
    }
    return Error;
}

static DWORD WINAPI
ProviderDisconnect(const LIBERNT_VPN_PROFILE *Profile)
{
    if (!Profile || Profile->Size != sizeof(*Profile))
        return ERROR_INVALID_PARAMETER;
    for (SIZE_T Index = 0; Index < Tunnels.size(); Index++)
    {
        if (IsEqualGUID(Tunnels[Index].Id, Profile->Id))
        {
            DWORD Error = RollbackTunnel(&Tunnels[Index]);
            if (Error != ERROR_SUCCESS)
                return Error;
            Tunnels.erase(Tunnels.begin() + Index);
            return ERROR_SUCCESS;
        }
    }
    WIREGUARD_ADAPTER_HANDLE Adapter = OpenAdapter(Profile->Name);
    if (!Adapter)
        return GetLastError();
    SetAdapterState(Adapter, WIREGUARD_ADAPTER_STATE_DOWN);
    CloseAdapter(Adapter);
    return ERROR_SUCCESS;
}

static DWORD WINAPI
ProviderQueryState(const LIBERNT_VPN_PROFILE *Profile, LIBERNT_VPN_CONNECTION_STATE *State)
{
    if (!Profile || Profile->Size != sizeof(*Profile) || !State)
        return ERROR_INVALID_PARAMETER;
    for (const WgTunnel &Tunnel : Tunnels)
    {
        if (IsEqualGUID(Tunnel.Id, Profile->Id))
        {
            *State = LiberntVpnConnected;
            return ERROR_SUCCESS;
        }
    }
    *State = LiberntVpnDisconnected;
    return ERROR_SUCCESS;
}

static const LIBERNT_VPN_PROVIDER_V1 Provider =
{
    sizeof(LIBERNT_VPN_PROVIDER_V1),
    LIBERNT_VPN_PROVIDER_VERSION,
    L"wireguard",
    ProviderInitialize,
    ProviderShutdown,
    ProviderConnect,
    ProviderDisconnect,
    ProviderQueryState
};

extern "C" __declspec(dllexport) const LIBERNT_VPN_PROVIDER_V1 *WINAPI
LiberntVpnGetProviderV1(VOID)
{
    return &Provider;
}
