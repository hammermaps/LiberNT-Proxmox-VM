/*
 * PROJECT:     LiberNT VPN Manager Service
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     VPN profile storage, provider dispatch and local IPC
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <winsock2.h>
#include <windows.h>
#include <sddl.h>
#include <wincrypt.h>
#include <objbase.h>
#include <strsafe.h>
#include <wtsapi32.h>
#include <libernt/vpnmanager.h>
#include <libernt/vpndns.h>
#include "vpnsvc_policy.h"

#define VPN_REGISTRY_PATH L"SYSTEM\\CurrentControlSet\\Services\\LiberntVpnSvc\\Profiles"
#define VPN_PROVIDER_DIRECTORY L"\\vpnproviders\\vpnprovider-"
#define VPN_PROVIDER_ENTRYPOINT "LiberntVpnGetProviderV1"
#define VPN_STOP_WAIT_HINT 5000
#define VPN_MAX_STORED_CONFIGURATION_BYTES (LIBERNT_VPN_MAX_CONFIGURATION_BYTES + 512)
#define VPN_PROVIDER_LIMIT 16

typedef struct _VPN_PROVIDER_MODULE
{
    HMODULE Module;
    LIBERNT_VPN_PROVIDER_V1 Interface;
} VPN_PROVIDER_MODULE;

static BOOL
VpnReadExact(HANDLE Pipe, PVOID Buffer, DWORD BufferBytes)
{
    BYTE *Cursor = Buffer;

    while (BufferBytes)
    {
        DWORD BytesRead = 0;

        if (!ReadFile(Pipe, Cursor, BufferBytes, &BytesRead, NULL) || BytesRead == 0)
            return FALSE;
        Cursor += BytesRead;
        BufferBytes -= BytesRead;
    }
    return TRUE;
}

static BOOL
VpnWriteExact(HANDLE Pipe, const VOID *Buffer, DWORD BufferBytes)
{
    const BYTE *Cursor = Buffer;

    while (BufferBytes)
    {
        DWORD BytesWritten = 0;

        if (!WriteFile(Pipe, Cursor, BufferBytes, &BytesWritten, NULL) || BytesWritten == 0)
            return FALSE;
        Cursor += BytesWritten;
        BufferBytes -= BytesWritten;
    }
    return TRUE;
}

static BOOL
VpnHasTerminator(PCWSTR Text, SIZE_T TextChars)
{
    SIZE_T Index;

    for (Index = 0; Index < TextChars; Index++)
    {
        if (Text[Index] == UNICODE_NULL)
            return Index != 0;
    }
    return FALSE;
}

static const WCHAR ServiceName[] = L"LiberntVpnSvc";
static SERVICE_STATUS_HANDLE ServiceStatusHandle;
static SERVICE_STATUS ServiceStatus;
static HANDLE StopEvent;
static volatile LONG ServiceStopping;
static SRWLOCK ProviderLock = SRWLOCK_INIT;
static VPN_PROVIDER_MODULE ProviderModules[VPN_PROVIDER_LIMIT];

static VOID
VpnReportStatus(DWORD State, DWORD Error, DWORD WaitHint)
{
    ServiceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    ServiceStatus.dwCurrentState = State;
    ServiceStatus.dwControlsAccepted = State == SERVICE_RUNNING ?
        SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE : 0;
    ServiceStatus.dwWin32ExitCode = Error;
    ServiceStatus.dwServiceSpecificExitCode = 0;
    ServiceStatus.dwWaitHint = WaitHint;
    ServiceStatus.dwCheckPoint = State == SERVICE_RUNNING || State == SERVICE_STOPPED ? 0 :
                                 ServiceStatus.dwCheckPoint + 1;
    SetServiceStatus(ServiceStatusHandle, &ServiceStatus);
}

static DWORD
VpnClientSidString(PWSTR SidString, SIZE_T SidStringChars)
{
    HANDLE Token = NULL;
    PTOKEN_USER UserInfo = NULL;
    DWORD TokenBytes = 0;
    DWORD Error = ERROR_ACCESS_DENIED;
    LPWSTR AllocatedSid = NULL;

    if (!OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &Token))
    {
        if (GetLastError() != ERROR_NO_TOKEN || !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token))
            return GetLastError();
    }
    GetTokenInformation(Token, TokenUser, NULL, 0, &TokenBytes);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        goto Exit;
    UserInfo = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, TokenBytes);
    if (!UserInfo)
    {
        Error = ERROR_NOT_ENOUGH_MEMORY;
        goto Exit;
    }
    if (!GetTokenInformation(Token, TokenUser, UserInfo, TokenBytes, &TokenBytes))
        goto Exit;
    if (!ConvertSidToStringSidW(UserInfo->User.Sid, &AllocatedSid))
        goto Exit;
    if (lstrlenW(AllocatedSid) >= SidStringChars)
    {
        Error = ERROR_INSUFFICIENT_BUFFER;
        goto Exit;
    }
    Error = StringCchCopyW(SidString, SidStringChars, AllocatedSid) == S_OK ? ERROR_SUCCESS :
            ERROR_INSUFFICIENT_BUFFER;

Exit:
    if (AllocatedSid)
        LocalFree(AllocatedSid);
    if (UserInfo)
        HeapFree(GetProcessHeap(), 0, UserInfo);
    if (Token)
        CloseHandle(Token);
    return Error;
}

static BOOL
VpnValidIdentifier(PCWSTR Text, SIZE_T TextChars)
{
    SIZE_T Index;

    for (Index = 0; Index < TextChars && Text[Index]; Index++)
    {
        WCHAR Character = Text[Index];

        if (!((Character >= L'a' && Character <= L'z') || (Character >= L'A' && Character <= L'Z') ||
              (Character >= L'0' && Character <= L'9') || Character == L'-' || Character == L'_'))
            return FALSE;
    }
    return Index != 0 && Index < TextChars && Text[Index] == UNICODE_NULL;
}

static DWORD
VpnProfileKeyPath(const LIBERNT_VPN_REQUEST *Request, PCWSTR Sid, PWSTR Path, SIZE_T PathChars)
{
    WCHAR ProfileId[40];
    HRESULT Result;

    if (!StringFromGUID2(&Request->ProfileId, ProfileId, ARRAYSIZE(ProfileId)))
        return ERROR_INVALID_PARAMETER;
    if (Request->ProfileFlags & LIBERNT_VPN_PROFILE_SYSTEM_SCOPE)
        Result = StringCchPrintfW(Path, PathChars, L"%s\\Machine\\%s", VPN_REGISTRY_PATH, ProfileId);
    else
        Result = StringCchPrintfW(Path, PathChars, L"%s\\Users\\%s\\%s", VPN_REGISTRY_PATH, Sid, ProfileId);
    return Result == S_OK ? ERROR_SUCCESS : ERROR_INSUFFICIENT_BUFFER;
}

static DWORD
VpnOpenProfileKey(const LIBERNT_VPN_REQUEST *Request, PCWSTR Sid, REGSAM Access, PHKEY Key)
{
    WCHAR Path[512];
    DWORD Error = VpnProfileKeyPath(Request, Sid, Path, ARRAYSIZE(Path));

    if (Error != ERROR_SUCCESS)
        return Error;
    return RegOpenKeyExW(HKEY_LOCAL_MACHINE, Path, 0, Access, Key);
}

static DWORD
VpnCreateProfileKey(const LIBERNT_VPN_REQUEST *Request, PCWSTR Sid, PHKEY Key)
{
    WCHAR Path[512];
    DWORD Disposition;
    DWORD Error = VpnProfileKeyPath(Request, Sid, Path, ARRAYSIZE(Path));

    if (Error != ERROR_SUCCESS)
        return Error;
    return RegCreateKeyExW(HKEY_LOCAL_MACHINE, Path, 0, NULL, 0, KEY_READ | KEY_WRITE,
                           NULL, Key, &Disposition);
}

static DWORD
VpnReadProfile(HKEY Key, const GUID *Id, ULONG Flags, LIBERNT_VPN_PROFILE *Profile)
{
    DWORD Type, Bytes;

    ZeroMemory(Profile, sizeof(*Profile));
    Profile->Size = sizeof(*Profile);
    Profile->Id = *Id;
    Profile->Flags = Flags;
    Bytes = sizeof(Profile->Name);
    if (RegQueryValueExW(Key, L"Name", NULL, &Type, (BYTE *)Profile->Name, &Bytes) != ERROR_SUCCESS ||
        Type != REG_SZ || Bytes < sizeof(WCHAR) || Bytes > sizeof(Profile->Name) ||
        (Bytes % sizeof(WCHAR)) != 0 || !VpnHasTerminator(Profile->Name, Bytes / sizeof(WCHAR)))
        return ERROR_INVALID_DATA;
    Bytes = sizeof(Profile->ProviderId);
    if (RegQueryValueExW(Key, L"Provider", NULL, &Type, (BYTE *)Profile->ProviderId, &Bytes) != ERROR_SUCCESS ||
        Type != REG_SZ || Bytes < sizeof(WCHAR) || Bytes > sizeof(Profile->ProviderId) ||
        (Bytes % sizeof(WCHAR)) != 0 || !VpnHasTerminator(Profile->ProviderId, Bytes / sizeof(WCHAR)))
        return ERROR_INVALID_DATA;
    Bytes = sizeof(Profile->StartupMode);
    if (RegQueryValueExW(Key, L"StartupMode", NULL, &Type, (BYTE *)&Profile->StartupMode, &Bytes) != ERROR_SUCCESS ||
        Type != REG_DWORD || Bytes != sizeof(Profile->StartupMode) ||
        Profile->StartupMode > LiberntVpnStartupLogon)
        return ERROR_INVALID_DATA;
    Bytes = sizeof(Profile->State);
    if (RegQueryValueExW(Key, L"State", NULL, &Type, (BYTE *)&Profile->State, &Bytes) != ERROR_SUCCESS ||
        Type != REG_DWORD || Bytes != sizeof(Profile->State) ||
        Profile->State > LiberntVpnFailed)
        Profile->State = LiberntVpnDisconnected;
    return ERROR_SUCCESS;
}

static DWORD
VpnEnumerateScope(PCWSTR Path, ULONG Flags, LIBERNT_VPN_REPLY *Reply)
{
    HKEY Root = NULL;
    DWORD Error;
    DWORD Index;

    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, Path, 0, KEY_ENUMERATE_SUB_KEYS, &Root);
    if (Error == ERROR_FILE_NOT_FOUND)
        return ERROR_SUCCESS;
    if (Error != ERROR_SUCCESS)
        return Error;
    for (Index = 0; Reply->ProfileCount < LIBERNT_VPN_MAX_PROFILES; Index++)
    {
        WCHAR Name[40];
        DWORD NameChars = ARRAYSIZE(Name);
        HKEY Key = NULL;
        GUID Id;
        LIBERNT_VPN_PROFILE *Profile;

        Error = RegEnumKeyExW(Root, Index, Name, &NameChars, NULL, NULL, NULL, NULL);
        if (Error == ERROR_NO_MORE_ITEMS)
        {
            Error = ERROR_SUCCESS;
            break;
        }
        if (Error != ERROR_SUCCESS)
            break;
        if (CLSIDFromString(Name, &Id) != NOERROR || RegOpenKeyExW(Root, Name, 0, KEY_QUERY_VALUE, &Key) != ERROR_SUCCESS)
            continue;
        Profile = &Reply->Profiles[Reply->ProfileCount];
        Error = VpnReadProfile(Key, &Id, Flags, Profile);
        RegCloseKey(Key);
        if (Error == ERROR_SUCCESS)
            Reply->ProfileCount++;
        else
            Error = ERROR_SUCCESS;
    }
    RegCloseKey(Root);
    return Error;
}

static DWORD
VpnEnumerateProfiles(PCWSTR Sid, LIBERNT_VPN_REPLY *Reply)
{
    WCHAR Path[512];
    DWORD Error;

    Error = VpnEnumerateScope(VPN_REGISTRY_PATH L"\\Machine", LIBERNT_VPN_PROFILE_SYSTEM_SCOPE, Reply);
    if (Error != ERROR_SUCCESS)
        return Error;
    if (FAILED(StringCchPrintfW(Path, ARRAYSIZE(Path), L"%s\\Users\\%s", VPN_REGISTRY_PATH, Sid)))
        return ERROR_INSUFFICIENT_BUFFER;
    return VpnEnumerateScope(Path, 0, Reply);
}

static DWORD
VpnWriteProfile(const LIBERNT_VPN_REQUEST *Request, PCWSTR Sid, const BYTE *Configuration)
{
    HKEY Key = NULL;
    DWORD Error;
    DWORD Bytes;
    DATA_BLOB PlainConfiguration;
    DATA_BLOB ProtectedConfiguration;

    if (!VpnValidIdentifier(Request->ProviderId, ARRAYSIZE(Request->ProviderId)) ||
        !VpnHasTerminator(Request->Name, ARRAYSIZE(Request->Name)) ||
        Request->StartupMode > LiberntVpnStartupLogon ||
        (Request->ProfileFlags & ~LIBERNT_VPN_PROFILE_SYSTEM_SCOPE) != 0 ||
        ((Request->ProfileFlags & LIBERNT_VPN_PROFILE_SYSTEM_SCOPE) &&
         Request->StartupMode == LiberntVpnStartupLogon) ||
        (!(Request->ProfileFlags & LIBERNT_VPN_PROFILE_SYSTEM_SCOPE) &&
         Request->StartupMode == LiberntVpnStartupSystem) ||
        Request->ConfigurationBytes == 0 || Request->ConfigurationBytes > LIBERNT_VPN_MAX_CONFIGURATION_BYTES)
        return ERROR_INVALID_PARAMETER;
    Error = VpnCreateProfileKey(Request, Sid, &Key);
    if (Error != ERROR_SUCCESS)
        return Error;
    PlainConfiguration.pbData = (BYTE *)Configuration;
    PlainConfiguration.cbData = Request->ConfigurationBytes;
    ProtectedConfiguration.pbData = NULL;
    ProtectedConfiguration.cbData = 0;
    if (!CryptProtectData(&PlainConfiguration, L"LiberNT VPN profile", NULL, NULL, NULL,
                          CRYPTPROTECT_LOCAL_MACHINE | CRYPTPROTECT_UI_FORBIDDEN,
                          &ProtectedConfiguration))
    {
        RegCloseKey(Key);
        return GetLastError();
    }
    Bytes = ((DWORD)lstrlenW(Request->Name) + 1) * sizeof(WCHAR);
    Error = RegSetValueExW(Key, L"Name", 0, REG_SZ, (const BYTE *)Request->Name, Bytes);
    if (Error == ERROR_SUCCESS)
    {
        Bytes = ((DWORD)lstrlenW(Request->ProviderId) + 1) * sizeof(WCHAR);
        Error = RegSetValueExW(Key, L"Provider", 0, REG_SZ, (const BYTE *)Request->ProviderId, Bytes);
    }
    if (Error == ERROR_SUCCESS)
        Error = RegSetValueExW(Key, L"StartupMode", 0, REG_DWORD, (const BYTE *)&Request->StartupMode,
                               sizeof(Request->StartupMode));
    if (Error == ERROR_SUCCESS)
        Error = RegSetValueExW(Key, L"Flags", 0, REG_DWORD, (const BYTE *)&Request->ProfileFlags,
                               sizeof(Request->ProfileFlags));
    if (Error == ERROR_SUCCESS)
        Error = RegSetValueExW(Key, L"Configuration", 0, REG_BINARY, ProtectedConfiguration.pbData,
                               ProtectedConfiguration.cbData);
    if (Error == ERROR_SUCCESS)
    {
        DWORD State = LiberntVpnDisconnected;
        Error = RegSetValueExW(Key, L"State", 0, REG_DWORD, (const BYTE *)&State, sizeof(State));
    }
    SecureZeroMemory(ProtectedConfiguration.pbData, ProtectedConfiguration.cbData);
    LocalFree(ProtectedConfiguration.pbData);
    RegCloseKey(Key);
    return Error;
}

static DWORD
VpnUpdateStartupMode(const LIBERNT_VPN_REQUEST *Request, PCWSTR Sid)
{
    HKEY Key = NULL;
    DWORD Error;

    if (Request->StartupMode > LiberntVpnStartupLogon)
        return ERROR_INVALID_PARAMETER;
    if (((Request->ProfileFlags & LIBERNT_VPN_PROFILE_SYSTEM_SCOPE) &&
         Request->StartupMode == LiberntVpnStartupLogon) ||
        (!(Request->ProfileFlags & LIBERNT_VPN_PROFILE_SYSTEM_SCOPE) &&
         Request->StartupMode == LiberntVpnStartupSystem))
        return ERROR_INVALID_PARAMETER;
    Error = VpnOpenProfileKey(Request, Sid, KEY_SET_VALUE, &Key);
    if (Error == ERROR_SUCCESS)
    {
        Error = RegSetValueExW(Key, L"StartupMode", 0, REG_DWORD,
                               (const BYTE *)&Request->StartupMode, sizeof(Request->StartupMode));
        RegCloseKey(Key);
    }
    return Error;
}

static DWORD
VpnDeleteProfile(const LIBERNT_VPN_REQUEST *Request, PCWSTR Sid)
{
    WCHAR Path[512];
    DWORD Error = VpnProfileKeyPath(Request, Sid, Path, ARRAYSIZE(Path));

    if (Error != ERROR_SUCCESS)
        return Error;
    return RegDeleteTreeW(HKEY_LOCAL_MACHINE, Path);
}

static DWORD
VpnSetProfileState(const LIBERNT_VPN_REQUEST *Request, PCWSTR Sid, LIBERNT_VPN_CONNECTION_STATE State)
{
    HKEY Key = NULL;
    DWORD Error = VpnOpenProfileKey(Request, Sid, KEY_SET_VALUE, &Key);

    if (Error == ERROR_SUCCESS)
    {
        Error = RegSetValueExW(Key, L"State", 0, REG_DWORD, (const BYTE *)&State, sizeof(State));
        RegCloseKey(Key);
    }
    return Error;
}

static DWORD
VpnDispatchProvider(const LIBERNT_VPN_REQUEST *Request, PCWSTR Sid, BOOL Connect)
{
    WCHAR SystemDirectory[MAX_PATH];
    WCHAR ProviderPath[MAX_PATH];
    DWORD SystemDirectoryChars;
    HKEY Key = NULL;
    DWORD ConfigurationBytes = 0;
    DWORD StoredConfigurationBytes = 0;
    DWORD Type;
    BYTE *StoredConfiguration = NULL;
    BYTE *Configuration = NULL;
    DATA_BLOB EncryptedConfiguration;
    DATA_BLOB PlainConfiguration;
    LIBERNT_VPN_PROFILE Profile;
    VPN_PROVIDER_MODULE *ProviderModule = NULL;
    HMODULE Module;
    LIBERNT_VPN_GET_PROVIDER_V1 GetProvider;
    const LIBERNT_VPN_PROVIDER_V1 *Provider;
    DWORD Error;

    Error = VpnOpenProfileKey(Request, Sid, KEY_QUERY_VALUE, &Key);
    if (Error != ERROR_SUCCESS)
        return Error;
    Error = VpnReadProfile(Key, &Request->ProfileId, Request->ProfileFlags, &Profile);
    if (Error != ERROR_SUCCESS)
        goto Exit;
    if (Connect)
    {
        Error = RegQueryValueExW(Key, L"Configuration", NULL, &Type, NULL, &ConfigurationBytes);
        if (Error != ERROR_SUCCESS || Type != REG_BINARY || ConfigurationBytes == 0 ||
            ConfigurationBytes > VPN_MAX_STORED_CONFIGURATION_BYTES)
        {
            Error = ERROR_INVALID_DATA;
            goto Exit;
        }
        StoredConfigurationBytes = ConfigurationBytes;
        StoredConfiguration = HeapAlloc(GetProcessHeap(), 0, ConfigurationBytes);
        if (!StoredConfiguration)
        {
            Error = ERROR_NOT_ENOUGH_MEMORY;
            goto Exit;
        }
        Error = RegQueryValueExW(Key, L"Configuration", NULL, &Type, StoredConfiguration, &ConfigurationBytes);
        if (Error != ERROR_SUCCESS)
            goto Exit;
        EncryptedConfiguration.pbData = StoredConfiguration;
        EncryptedConfiguration.cbData = ConfigurationBytes;
        PlainConfiguration.pbData = NULL;
        PlainConfiguration.cbData = 0;
        if (!CryptUnprotectData(&EncryptedConfiguration, NULL, NULL, NULL, NULL,
                                CRYPTPROTECT_UI_FORBIDDEN, &PlainConfiguration))
        {
            Error = GetLastError();
            goto Exit;
        }
        if (PlainConfiguration.cbData == 0 || PlainConfiguration.cbData > LIBERNT_VPN_MAX_CONFIGURATION_BYTES)
        {
            SecureZeroMemory(PlainConfiguration.pbData, PlainConfiguration.cbData);
            LocalFree(PlainConfiguration.pbData);
            Error = ERROR_INVALID_DATA;
            goto Exit;
        }
        Configuration = PlainConfiguration.pbData;
        ConfigurationBytes = PlainConfiguration.cbData;
    }
    SystemDirectoryChars = GetSystemDirectoryW(SystemDirectory, ARRAYSIZE(SystemDirectory));
    if (!SystemDirectoryChars || SystemDirectoryChars >= ARRAYSIZE(SystemDirectory) ||
        FAILED(StringCchPrintfW(ProviderPath, ARRAYSIZE(ProviderPath), L"%s%s%s.dll", SystemDirectory,
                                VPN_PROVIDER_DIRECTORY, Profile.ProviderId)))
    {
        Error = ERROR_INSUFFICIENT_BUFFER;
        goto Exit;
    }
    AcquireSRWLockExclusive(&ProviderLock);
    if (!VpnCanDispatchProvider(InterlockedCompareExchange(&ServiceStopping, 0, 0) != 0))
    {
        ReleaseSRWLockExclusive(&ProviderLock);
        Error = ERROR_SERVICE_NOT_ACTIVE;
        goto Exit;
    }
    for (DWORD Index = 0; Index < VPN_PROVIDER_LIMIT; Index++)
    {
        if (ProviderModules[Index].Module &&
            lstrcmpiW(ProviderModules[Index].Interface.Id, Profile.ProviderId) == 0)
        {
            ProviderModule = &ProviderModules[Index];
            break;
        }
    }
    if (!ProviderModule)
    {
        for (DWORD Index = 0; Index < VPN_PROVIDER_LIMIT; Index++)
        {
            if (!ProviderModules[Index].Module)
            {
                ProviderModule = &ProviderModules[Index];
                break;
            }
        }
        if (!ProviderModule)
        {
            Error = ERROR_TOO_MANY_OPEN_FILES;
            ReleaseSRWLockExclusive(&ProviderLock);
            goto Exit;
        }
        Module = LoadLibraryW(ProviderPath);
        if (!Module)
        {
            Error = GetLastError();
            ProviderModule = NULL;
            ReleaseSRWLockExclusive(&ProviderLock);
            goto Exit;
        }
        GetProvider = (LIBERNT_VPN_GET_PROVIDER_V1)GetProcAddress(Module, VPN_PROVIDER_ENTRYPOINT);
        Provider = GetProvider ? GetProvider() : NULL;
        if (!Provider || Provider->Version != LIBERNT_VPN_PROVIDER_VERSION || Provider->Size < sizeof(*Provider) ||
            lstrcmpiW(Provider->Id, Profile.ProviderId) != 0 || !Provider->Initialize || !Provider->Shutdown ||
            !Provider->Connect || !Provider->Disconnect || !Provider->QueryState)
        {
            FreeLibrary(Module);
            ProviderModule = NULL;
            Error = ERROR_INVALID_DATA;
            ReleaseSRWLockExclusive(&ProviderLock);
            goto Exit;
        }
        CopyMemory(&ProviderModule->Interface, Provider, sizeof(ProviderModule->Interface));
        Error = ProviderModule->Interface.Initialize();
        if (Error != ERROR_SUCCESS)
        {
            FreeLibrary(Module);
            ZeroMemory(ProviderModule, sizeof(*ProviderModule));
            ProviderModule = NULL;
            ReleaseSRWLockExclusive(&ProviderLock);
            goto Exit;
        }
        ProviderModule->Module = Module;
    }
    Error = ERROR_SUCCESS;
    if (Error == ERROR_SUCCESS)
    {
        if (Connect)
            Error = ProviderModule->Interface.Connect(&Profile, Configuration, ConfigurationBytes);
        else
            Error = ProviderModule->Interface.Disconnect(&Profile);
    }
    if (Error == ERROR_SUCCESS)
    {
        LIBERNT_VPN_CONNECTION_STATE State = Connect ? LiberntVpnConnected : LiberntVpnDisconnected;
        Error = VpnSetProfileState(Request, Sid, State);
    }
    ReleaseSRWLockExclusive(&ProviderLock);

Exit:
    if (Configuration)
    {
        SecureZeroMemory(Configuration, ConfigurationBytes);
        LocalFree(Configuration);
    }
    if (StoredConfiguration)
    {
        SecureZeroMemory(StoredConfiguration, StoredConfigurationBytes);
        HeapFree(GetProcessHeap(), 0, StoredConfiguration);
    }
    if (Key)
        RegCloseKey(Key);
    return Error;
}

static VOID
VpnUnloadProviders(VOID)
{
    InterlockedExchange(&ServiceStopping, TRUE);
    AcquireSRWLockExclusive(&ProviderLock);
    for (DWORD Index = 0; Index < VPN_PROVIDER_LIMIT; Index++)
    {
        VPN_PROVIDER_MODULE *ProviderModule = &ProviderModules[Index];

        if (!ProviderModule->Module)
            continue;
        ProviderModule->Interface.Shutdown();
        FreeLibrary(ProviderModule->Module);
        ZeroMemory(ProviderModule, sizeof(*ProviderModule));
    }
    ReleaseSRWLockExclusive(&ProviderLock);
}

static DWORD
VpnRunStartupProfiles(PCWSTR Sid, BOOL SystemScope)
{
    WCHAR Path[512];
    HKEY Root = NULL;
    DWORD Error;
    DWORD Index;
    ULONG ProfileFlags = SystemScope ? LIBERNT_VPN_PROFILE_SYSTEM_SCOPE : 0;
    LIBERNT_VPN_STARTUP_MODE StartupMode = SystemScope ? LiberntVpnStartupSystem : LiberntVpnStartupLogon;

    if (SystemScope)
        Error = StringCchCopyW(Path, ARRAYSIZE(Path), VPN_REGISTRY_PATH L"\\Machine") == S_OK ?
                ERROR_SUCCESS : ERROR_INSUFFICIENT_BUFFER;
    else if (FAILED(StringCchPrintfW(Path, ARRAYSIZE(Path), L"%s\\Users\\%s", VPN_REGISTRY_PATH, Sid)))
        Error = ERROR_INSUFFICIENT_BUFFER;
    else
        Error = ERROR_SUCCESS;
    if (Error != ERROR_SUCCESS)
        return Error;
    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, Path, 0, KEY_ENUMERATE_SUB_KEYS, &Root);
    if (Error == ERROR_FILE_NOT_FOUND)
        return ERROR_SUCCESS;
    if (Error != ERROR_SUCCESS)
        return Error;
    for (Index = 0; ; Index++)
    {
        WCHAR Name[40];
        DWORD NameChars = ARRAYSIZE(Name);
        HKEY Key = NULL;
        GUID Id;
        LIBERNT_VPN_PROFILE Profile;
        LIBERNT_VPN_REQUEST Request;
        DWORD ProfileError;

        Error = RegEnumKeyExW(Root, Index, Name, &NameChars, NULL, NULL, NULL, NULL);
        if (Error == ERROR_NO_MORE_ITEMS)
        {
            Error = ERROR_SUCCESS;
            break;
        }
        if (Error != ERROR_SUCCESS)
            break;
        if (CLSIDFromString(Name, &Id) != NOERROR ||
            RegOpenKeyExW(Root, Name, 0, KEY_QUERY_VALUE, &Key) != ERROR_SUCCESS)
            continue;
        ProfileError = VpnReadProfile(Key, &Id, ProfileFlags, &Profile);
        RegCloseKey(Key);
        if (ProfileError != ERROR_SUCCESS || Profile.StartupMode != StartupMode ||
            Profile.State == LiberntVpnConnected)
            continue;
        ZeroMemory(&Request, sizeof(Request));
        Request.Size = sizeof(Request);
        Request.Version = LIBERNT_VPN_PROTOCOL_VERSION;
        Request.Operation = LiberntVpnConnect;
        Request.ProfileId = Id;
        Request.ProfileFlags = ProfileFlags;
        ProfileError = VpnDispatchProvider(&Request, Sid, TRUE);
        if (ProfileError != ERROR_SUCCESS)
            VpnSetProfileState(&Request, Sid, LiberntVpnFailed);
    }
    RegCloseKey(Root);
    return Error;
}

static DWORD
VpnResetProfileStates(PCWSTR Path)
{
    HKEY Root = NULL;
    DWORD Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, Path, 0, KEY_ENUMERATE_SUB_KEYS, &Root);
    DWORD Index;

    if (Error == ERROR_FILE_NOT_FOUND)
        return ERROR_SUCCESS;
    if (Error != ERROR_SUCCESS)
        return Error;
    for (Index = 0; ; Index++)
    {
        WCHAR Name[184];
        DWORD NameChars = ARRAYSIZE(Name);
        HKEY ProfileKey = NULL;
        DWORD State = LiberntVpnDisconnected;
        DWORD OpenError;

        Error = RegEnumKeyExW(Root, Index, Name, &NameChars, NULL, NULL, NULL, NULL);
        if (Error == ERROR_NO_MORE_ITEMS)
        {
            Error = ERROR_SUCCESS;
            break;
        }
        if (Error != ERROR_SUCCESS)
            break;
        OpenError = RegOpenKeyExW(Root, Name, 0, KEY_SET_VALUE, &ProfileKey);
        if (OpenError == ERROR_SUCCESS)
        {
            RegSetValueExW(ProfileKey, L"State", 0, REG_DWORD, (const BYTE *)&State, sizeof(State));
            RegCloseKey(ProfileKey);
        }
    }
    RegCloseKey(Root);
    return Error;
}

static DWORD
VpnResetAllProfileStates(VOID)
{
    WCHAR UsersPath[512];
    HKEY Users = NULL;
    DWORD Error = VpnResetProfileStates(VPN_REGISTRY_PATH L"\\Machine");
    DWORD Index;

    if (Error != ERROR_SUCCESS)
        return Error;
    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, VPN_REGISTRY_PATH L"\\Users", 0,
                          KEY_ENUMERATE_SUB_KEYS, &Users);
    if (Error == ERROR_FILE_NOT_FOUND)
        return ERROR_SUCCESS;
    if (Error != ERROR_SUCCESS)
        return Error;
    for (Index = 0; ; Index++)
    {
        WCHAR Sid[184];
        DWORD SidChars = ARRAYSIZE(Sid);

        Error = RegEnumKeyExW(Users, Index, Sid, &SidChars, NULL, NULL, NULL, NULL);
        if (Error == ERROR_NO_MORE_ITEMS)
        {
            Error = ERROR_SUCCESS;
            break;
        }
        if (Error != ERROR_SUCCESS)
            break;
        if (FAILED(StringCchPrintfW(UsersPath, ARRAYSIZE(UsersPath), L"%s\\Users\\%s",
                                    VPN_REGISTRY_PATH, Sid)))
        {
            Error = ERROR_INSUFFICIENT_BUFFER;
            break;
        }
        Error = VpnResetProfileStates(UsersPath);
        if (Error != ERROR_SUCCESS)
            break;
    }
    RegCloseKey(Users);
    return Error;
}

static DWORD WINAPI
VpnSessionStartupThread(LPVOID Context)
{
    DWORD SessionId = (DWORD)(ULONG_PTR)Context;
    HANDLE Token = NULL;
    PTOKEN_USER UserInfo = NULL;
    DWORD TokenBytes = 0;
    LPWSTR SidText = NULL;
    DWORD Error;

    if (!WTSQueryUserToken(SessionId, &Token))
        return GetLastError();
    GetTokenInformation(Token, TokenUser, NULL, 0, &TokenBytes);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER)
    {
        Error = GetLastError();
        goto Exit;
    }
    UserInfo = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, TokenBytes);
    if (!UserInfo)
    {
        Error = ERROR_NOT_ENOUGH_MEMORY;
        goto Exit;
    }
    if (!GetTokenInformation(Token, TokenUser, UserInfo, TokenBytes, &TokenBytes) ||
        !ConvertSidToStringSidW(UserInfo->User.Sid, &SidText))
    {
        Error = GetLastError();
        goto Exit;
    }
    Error = VpnRunStartupProfiles(SidText, FALSE);

Exit:
    if (SidText)
        LocalFree(SidText);
    if (UserInfo)
        HeapFree(GetProcessHeap(), 0, UserInfo);
    CloseHandle(Token);
    return Error;
}

static DWORD WINAPI
VpnMachineStartupThread(LPVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    return VpnRunStartupProfiles(L"", TRUE);
}

static BOOL
VpnIsAdministrator(VOID)
{
    SID_IDENTIFIER_AUTHORITY Authority = SECURITY_NT_AUTHORITY;
    PSID AdminSid = NULL;
    BOOL IsAdmin = FALSE;

    if (AllocateAndInitializeSid(&Authority, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &AdminSid))
    {
        CheckTokenMembership(NULL, AdminSid, &IsAdmin);
        FreeSid(AdminSid);
    }
    return IsAdmin;
}

static DWORD
VpnHandleRequest(const LIBERNT_VPN_REQUEST *Request, const BYTE *Configuration,
                 LIBERNT_VPN_REPLY *Reply, PCWSTR Sid, BOOL IsAdmin)
{
    if (Request->Size != sizeof(*Request) || Request->Version != LIBERNT_VPN_PROTOCOL_VERSION ||
        Request->ConfigurationBytes > LIBERNT_VPN_MAX_CONFIGURATION_BYTES)
        return ERROR_INVALID_DATA;
    if (!VpnCanOperateSystemProfile(Request->Operation,
                                    (Request->ProfileFlags & LIBERNT_VPN_PROFILE_SYSTEM_SCOPE) != 0,
                                    IsAdmin))
        return ERROR_ACCESS_DENIED;
    switch (Request->Operation)
    {
        case LiberntVpnEnumerateProfiles:
            return VpnEnumerateProfiles(Sid, Reply);
        case LiberntVpnSaveProfile:
            if (Request->ConfigurationBytes == 0 || !Configuration)
                return ERROR_INVALID_PARAMETER;
            return VpnWriteProfile(Request, Sid, Configuration);
        case LiberntVpnDeleteProfile:
            return VpnDeleteProfile(Request, Sid);
        case LiberntVpnSetStartupMode:
            return VpnUpdateStartupMode(Request, Sid);
        case LiberntVpnConnect:
            return VpnDispatchProvider(Request, Sid, TRUE);
        case LiberntVpnDisconnect:
            return VpnDispatchProvider(Request, Sid, FALSE);
        case LiberntVpnQueryStatus:
        {
            HKEY Key = NULL;
            LIBERNT_VPN_PROFILE Profile;
            DWORD Error = VpnOpenProfileKey(Request, Sid, KEY_QUERY_VALUE, &Key);

            if (Error == ERROR_SUCCESS)
            {
                Error = VpnReadProfile(Key, &Request->ProfileId, Request->ProfileFlags, &Profile);
                if (Error == ERROR_SUCCESS)
                {
                    Reply->Profiles[0] = Profile;
                    Reply->ProfileCount = 1;
                }
                RegCloseKey(Key);
            }
            return Error;
        }
        default:
            return ERROR_INVALID_FUNCTION;
    }
}

static DWORD WINAPI
VpnPipeThreadRoutine(LPVOID Context)
{
    SECURITY_ATTRIBUTES SecurityAttributes;
    PSECURITY_DESCRIPTOR SecurityDescriptor = NULL;

    UNREFERENCED_PARAMETER(Context);
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;SY)(A;;GRGW;;;BA)(A;;GRGW;;;IU)", SDDL_REVISION_1,
            &SecurityDescriptor, NULL))
        return GetLastError();
    SecurityAttributes.nLength = sizeof(SecurityAttributes);
    SecurityAttributes.lpSecurityDescriptor = SecurityDescriptor;
    SecurityAttributes.bInheritHandle = FALSE;
    while (WaitForSingleObject(StopEvent, 0) == WAIT_TIMEOUT)
    {
        HANDLE Pipe = CreateNamedPipeW(LIBERNT_VPN_PIPE_NAME,
                                       PIPE_ACCESS_DUPLEX,
                                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                       1,
                                       sizeof(LIBERNT_VPN_REPLY),
                                       sizeof(LIBERNT_VPN_REQUEST) + LIBERNT_VPN_MAX_CONFIGURATION_BYTES,
                                       0,
                                       &SecurityAttributes);
        if (Pipe == INVALID_HANDLE_VALUE)
            break;
        if (ConnectNamedPipe(Pipe, NULL) || GetLastError() == ERROR_PIPE_CONNECTED)
        {
            LIBERNT_VPN_REQUEST Request;
            LIBERNT_VPN_REPLY *Reply = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Reply));
            BYTE *Configuration = NULL;
            WCHAR Sid[184];
            DWORD Error = ERROR_NOT_ENOUGH_MEMORY;
            BOOL IsAdmin = FALSE;

            if (Reply && VpnReadExact(Pipe, &Request, sizeof(Request)))
            {
                Reply->Size = sizeof(*Reply);
                Reply->Version = LIBERNT_VPN_PROTOCOL_VERSION;
                if (Request.ConfigurationBytes <= LIBERNT_VPN_MAX_CONFIGURATION_BYTES)
                {
                    if (Request.ConfigurationBytes)
                    {
                        Configuration = HeapAlloc(GetProcessHeap(), 0, Request.ConfigurationBytes);
                        if (!Configuration || !VpnReadExact(Pipe, Configuration, Request.ConfigurationBytes))
                            Error = ERROR_INVALID_DATA;
                        else
                            Error = ERROR_SUCCESS;
                    }
                    else
                    {
                        Error = ERROR_SUCCESS;
                    }
                    if (Error == ERROR_SUCCESS && ImpersonateNamedPipeClient(Pipe))
                    {
                        Error = VpnClientSidString(Sid, ARRAYSIZE(Sid));
                        if (Error == ERROR_SUCCESS)
                            IsAdmin = VpnIsAdministrator();
                        RevertToSelf();
                    }
                    else if (Error == ERROR_SUCCESS)
                        Error = GetLastError();
                    if (Error == ERROR_SUCCESS)
                        Error = VpnHandleRequest(&Request, Configuration, Reply, Sid, IsAdmin);
                }
                else
                    Error = ERROR_INVALID_PARAMETER;
                Reply->Error = Error;
                VpnWriteExact(Pipe, Reply, sizeof(*Reply));
            }
            if (Configuration)
            {
                SecureZeroMemory(Configuration, Request.ConfigurationBytes);
                HeapFree(GetProcessHeap(), 0, Configuration);
            }
            if (Reply)
                HeapFree(GetProcessHeap(), 0, Reply);
            FlushFileBuffers(Pipe);
        }
        DisconnectNamedPipe(Pipe);
        CloseHandle(Pipe);
    }
    LocalFree(SecurityDescriptor);
    return NO_ERROR;
}

static DWORD WINAPI
VpnControlHandler(DWORD Control, DWORD EventType, LPVOID EventData, LPVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    switch (Control)
    {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN:
        {
            HANDLE Pipe;

            InterlockedExchange(&ServiceStopping, TRUE);
            VpnReportStatus(SERVICE_STOP_PENDING, NO_ERROR, VPN_STOP_WAIT_HINT);
            SetEvent(StopEvent);
            Pipe = CreateFileW(LIBERNT_VPN_PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                               OPEN_EXISTING, 0, NULL);
            if (Pipe != INVALID_HANDLE_VALUE)
                CloseHandle(Pipe);
            return NO_ERROR;
        }
        case SERVICE_CONTROL_INTERROGATE:
            SetServiceStatus(ServiceStatusHandle, &ServiceStatus);
            return NO_ERROR;
        case SERVICE_CONTROL_SESSIONCHANGE:
            if (EventType == WTS_SESSION_LOGON && EventData)
            {
                const WTSSESSION_NOTIFICATION *Notification = EventData;
                HANDLE Thread = CreateThread(NULL, 0, VpnSessionStartupThread,
                                             (LPVOID)(ULONG_PTR)Notification->dwSessionId, 0, NULL);
                if (Thread)
                    CloseHandle(Thread);
            }
            return NO_ERROR;
        default:
            return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

static VOID WINAPI
VpnServiceMain(DWORD ArgumentCount, LPWSTR *Arguments)
{
    HANDLE PipeThread;
    HKEY DnsPolicy;
    DWORD Error;

    UNREFERENCED_PARAMETER(ArgumentCount);
    UNREFERENCED_PARAMETER(Arguments);
    ServiceStatusHandle = RegisterServiceCtrlHandlerExW(ServiceName, VpnControlHandler, NULL);
    if (!ServiceStatusHandle)
        return;
    VpnReportStatus(SERVICE_START_PENDING, NO_ERROR, VPN_STOP_WAIT_HINT);
    Error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, LIBERNT_VPN_DNS_KEY, 0, NULL,
                            REG_OPTION_VOLATILE, KEY_SET_VALUE, NULL, &DnsPolicy, NULL);
    if (Error == ERROR_SUCCESS)
    {
        Error = RegDeleteValueW(DnsPolicy, LIBERNT_VPN_DNS_VALUE);
        RegCloseKey(DnsPolicy);
        if (Error == ERROR_FILE_NOT_FOUND)
            Error = ERROR_SUCCESS;
    }
    if (Error != ERROR_SUCCESS)
    {
        VpnReportStatus(SERVICE_STOPPED, Error, 0);
        return;
    }
    StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!StopEvent)
    {
        VpnReportStatus(SERVICE_STOPPED, GetLastError(), 0);
        return;
    }
    PipeThread = CreateThread(NULL, 0, VpnPipeThreadRoutine, NULL, 0, NULL);
    if (!PipeThread)
    {
        Error = GetLastError();
        CloseHandle(StopEvent);
        VpnReportStatus(SERVICE_STOPPED, Error, 0);
        return;
    }
    VpnReportStatus(SERVICE_RUNNING, NO_ERROR, 0);
    VpnResetAllProfileStates();
    {
        HANDLE StartupThread = CreateThread(NULL, 0, VpnMachineStartupThread, NULL, 0, NULL);
        if (StartupThread)
            CloseHandle(StartupThread);
    }
    WaitForSingleObject(PipeThread, INFINITE);
    CloseHandle(PipeThread);
    VpnUnloadProviders();
    CloseHandle(StopEvent);
    VpnReportStatus(SERVICE_STOPPED, NO_ERROR, 0);
}

int
wmain(int ArgumentCount, WCHAR **Arguments)
{
    SERVICE_TABLE_ENTRYW Services[] = {{(LPWSTR)ServiceName, VpnServiceMain}, {NULL, NULL}};

    UNREFERENCED_PARAMETER(ArgumentCount);
    UNREFERENCED_PARAMETER(Arguments);
    return StartServiceCtrlDispatcherW(Services) ? 0 : (int)GetLastError();
}
