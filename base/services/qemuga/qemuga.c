/*
 * PROJECT:     LiberNT QEMU Guest Agent
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     QEMU Guest Agent service for the Proxmox VirtIO Serial port
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <winsvc.h>
#include <strsafe.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#define QGA_PORT_PATH L"\\\\.\\org.qemu.guest_agent.0"
#define QGA_LINE_MAX 65536
#define QGA_REPLY_MAX 65536

typedef struct _QGA_BUFFER
{
    CHAR Data[QGA_REPLY_MAX];
    SIZE_T Length;
} QGA_BUFFER;

typedef struct _QGA_REQUEST
{
    CHAR Execute[64];
    CHAR Mode[16];
    CHAR Id[256];
    CHAR SyncId[256];
    BOOL HasId;
    BOOL HasArguments;
    BOOL ArgumentsEmpty;
    BOOL HasMode;
    BOOL Valid;
} QGA_REQUEST;

static SERVICE_STATUS_HANDLE ServiceStatusHandle;
static SERVICE_STATUS ServiceStatus;
static HANDLE StopEvent;

static VOID
QgaReportStatus(DWORD State, DWORD Error, DWORD WaitHint)
{
    ServiceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    ServiceStatus.dwCurrentState = State;
    ServiceStatus.dwControlsAccepted = State == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    ServiceStatus.dwWin32ExitCode = Error;
    ServiceStatus.dwServiceSpecificExitCode = 0;
    ServiceStatus.dwCheckPoint = State == SERVICE_START_PENDING || State == SERVICE_STOP_PENDING ? ServiceStatus.dwCheckPoint + 1 : 0;
    ServiceStatus.dwWaitHint = WaitHint;
    SetServiceStatus(ServiceStatusHandle, &ServiceStatus);
}

static DWORD WINAPI
QgaControlHandler(DWORD Control, DWORD EventType, LPVOID EventData, LPVOID Context)
{
    UNREFERENCED_PARAMETER(EventType);
    UNREFERENCED_PARAMETER(EventData);
    UNREFERENCED_PARAMETER(Context);

    if (Control == SERVICE_CONTROL_STOP || Control == SERVICE_CONTROL_SHUTDOWN)
    {
        QgaReportStatus(SERVICE_STOP_PENDING, NO_ERROR, 5000);
        SetEvent(StopEvent);
        return NO_ERROR;
    }
    if (Control == SERVICE_CONTROL_INTERROGATE)
    {
        SetServiceStatus(ServiceStatusHandle, &ServiceStatus);
        return NO_ERROR;
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

static BOOL
QgaAppend(QGA_BUFFER *Buffer, PCSTR Format, ...)
{
    HRESULT Result;
    va_list Args;
    SIZE_T Remaining = QGA_REPLY_MAX - Buffer->Length;

    if (Remaining == 0)
        return FALSE;
    va_start(Args, Format);
    Result = StringCchVPrintfA(Buffer->Data + Buffer->Length, Remaining, Format, Args);
    va_end(Args);
    if (FAILED(Result))
        return FALSE;
    Buffer->Length += lstrlenA(Buffer->Data + Buffer->Length);
    return TRUE;
}

static BOOL
QgaAppendJsonString(QGA_BUFFER *Buffer, PCSTR Text)
{
    const UCHAR *Current = (const UCHAR *)Text;

    if (!QgaAppend(Buffer, "\""))
        return FALSE;
    while (*Current)
    {
        if (*Current == '"' || *Current == '\\')
        {
            if (!QgaAppend(Buffer, "\\%c", *Current++))
                return FALSE;
        }
        else if (*Current < 0x20)
        {
            if (!QgaAppend(Buffer, "\\u%04x", *Current++))
                return FALSE;
        }
        else
        {
            CHAR Value[2] = { (CHAR)*Current++, 0 };
            if (!QgaAppend(Buffer, "%s", Value))
                return FALSE;
        }
    }
    return QgaAppend(Buffer, "\"");
}

static BOOL
QgaReadString(PCSTR *Cursor, PCSTR End, PSTR Output, SIZE_T OutputLength)
{
    SIZE_T Written = 0;

    if (*Cursor >= End || **Cursor != '"')
        return FALSE;
    (*Cursor)++;
    while (*Cursor < End && **Cursor != '"')
    {
        UCHAR Value = (UCHAR)*(*Cursor)++;
        if (Value == '\\')
        {
            if (*Cursor >= End)
                return FALSE;
            Value = (UCHAR)*(*Cursor)++;
            if (Value == '"' || Value == '\\' || Value == '/')
            {
            }
            else if (Value == 'b')
                Value = '\b';
            else if (Value == 'f')
                Value = '\f';
            else if (Value == 'n')
                Value = '\n';
            else if (Value == 'r')
                Value = '\r';
            else if (Value == 't')
                Value = '\t';
            else
                return FALSE;
        }
        if (Value < 0x20 || Written + 1 >= OutputLength)
            return FALSE;
        Output[Written++] = (CHAR)Value;
    }
    if (*Cursor >= End || **Cursor != '"')
        return FALSE;
    (*Cursor)++;
    Output[Written] = 0;
    return TRUE;
}

static VOID
QgaSkipWhitespace(PCSTR *Cursor, PCSTR End)
{
    while (*Cursor < End && (**Cursor == ' ' || **Cursor == '\t' || **Cursor == '\r' || **Cursor == '\n'))
        (*Cursor)++;
}

static BOOL
QgaSkipString(PCSTR *Cursor, PCSTR End)
{
    if (*Cursor >= End || *(*Cursor)++ != '"')
        return FALSE;
    while (*Cursor < End)
    {
        UCHAR Value = (UCHAR)*(*Cursor)++;
        ULONG Index;

        if (Value == '"')
            return TRUE;
        if (Value < 0x20)
            return FALSE;
        if (Value != '\\')
            continue;
        if (*Cursor >= End)
            return FALSE;
        Value = (UCHAR)*(*Cursor)++;
        if (Value == '"' || Value == '\\' || Value == '/')
            continue;
        if (Value == 'b' || Value == 'f' || Value == 'n' || Value == 'r' || Value == 't')
            continue;
        if (Value != 'u' || End - *Cursor < 4)
            return FALSE;
        for (Index = 0; Index < 4; Index++)
        {
            UCHAR Hex = (UCHAR)*(*Cursor)++;
            if (!((Hex >= '0' && Hex <= '9') || (Hex >= 'a' && Hex <= 'f') || (Hex >= 'A' && Hex <= 'F')))
                return FALSE;
        }
    }
    return FALSE;
}

static BOOL
QgaSkipValue(PCSTR *Cursor, PCSTR End, ULONG Depth)
{
    if (Depth > 32 || *Cursor >= End)
        return FALSE;
    QgaSkipWhitespace(Cursor, End);
    if (*Cursor >= End)
        return FALSE;
    if (**Cursor == '"')
        return QgaSkipString(Cursor, End);
    if (**Cursor == '{' || **Cursor == '[')
    {
        CHAR Closing = **Cursor == '{' ? '}' : ']';
        CHAR Opening = **Cursor;
        (*Cursor)++;
        QgaSkipWhitespace(Cursor, End);
        if (*Cursor < End && **Cursor == Closing)
        {
            (*Cursor)++;
            return TRUE;
        }
        for (;;)
        {
            if (Opening == '{')
            {
                if (!QgaSkipString(Cursor, End))
                    return FALSE;
                QgaSkipWhitespace(Cursor, End);
                if (*Cursor >= End || *(*Cursor)++ != ':')
                    return FALSE;
            }
            if (!QgaSkipValue(Cursor, End, Depth + 1))
                return FALSE;
            QgaSkipWhitespace(Cursor, End);
            if (*Cursor >= End)
                return FALSE;
            if (**Cursor == Closing)
            {
                (*Cursor)++;
                return TRUE;
            }
            if (*(*Cursor)++ != ',')
                return FALSE;
            QgaSkipWhitespace(Cursor, End);
        }
    }
    {
        PCSTR Start = *Cursor;
        if (**Cursor == '-' || (**Cursor >= '0' && **Cursor <= '9'))
        {
            if (**Cursor == '-')
                (*Cursor)++;
            if (*Cursor >= End)
                return FALSE;
            if (**Cursor == '0')
                (*Cursor)++;
            else
            {
                if (**Cursor < '1' || **Cursor > '9')
                    return FALSE;
                while (*Cursor < End && **Cursor >= '0' && **Cursor <= '9')
                    (*Cursor)++;
            }
            if (*Cursor < End && **Cursor == '.')
            {
                (*Cursor)++;
                if (*Cursor >= End || **Cursor < '0' || **Cursor > '9')
                    return FALSE;
                while (*Cursor < End && **Cursor >= '0' && **Cursor <= '9')
                    (*Cursor)++;
            }
            if (*Cursor < End && (**Cursor == 'e' || **Cursor == 'E'))
            {
                (*Cursor)++;
                if (*Cursor < End && (**Cursor == '+' || **Cursor == '-'))
                    (*Cursor)++;
                if (*Cursor >= End || **Cursor < '0' || **Cursor > '9')
                    return FALSE;
                while (*Cursor < End && **Cursor >= '0' && **Cursor <= '9')
                    (*Cursor)++;
            }
            return *Cursor > Start;
        }
        if (End - *Cursor >= 4 && memcmp(*Cursor, "true", 4) == 0)
        {
            *Cursor += 4;
            return TRUE;
        }
        if (End - *Cursor >= 5 && memcmp(*Cursor, "false", 5) == 0)
        {
            *Cursor += 5;
            return TRUE;
        }
        if (End - *Cursor >= 4 && memcmp(*Cursor, "null", 4) == 0)
        {
            *Cursor += 4;
            return TRUE;
        }
        return FALSE;
    }
}

static BOOL
QgaCopyJsonValue(PCSTR *Cursor, PCSTR End, PSTR Output, SIZE_T OutputLength)
{
    PCSTR Start;
    SIZE_T Length;

    QgaSkipWhitespace(Cursor, End);
    Start = *Cursor;
    if (!QgaSkipValue(Cursor, End, 0))
        return FALSE;
    Length = (SIZE_T)(*Cursor - Start);
    if (Length == 0 || Length >= OutputLength)
        return FALSE;
    CopyMemory(Output, Start, Length);
    Output[Length] = 0;
    return TRUE;
}

static BOOL
QgaParseArguments(PCSTR *Cursor, PCSTR End, QGA_REQUEST *Request)
{
    CHAR Key[64];

    QgaSkipWhitespace(Cursor, End);
    if (*Cursor >= End || *(*Cursor)++ != '{')
        return FALSE;
    QgaSkipWhitespace(Cursor, End);
    if (*Cursor < End && **Cursor == '}')
    {
        (*Cursor)++;
        Request->ArgumentsEmpty = TRUE;
        return TRUE;
    }
    for (;;)
    {
        if (!QgaReadString(Cursor, End, Key, ARRAYSIZE(Key)))
            return FALSE;
        QgaSkipWhitespace(Cursor, End);
        if (*Cursor >= End || *(*Cursor)++ != ':')
            return FALSE;
        QgaSkipWhitespace(Cursor, End);
        if (strcmp(Key, "mode") == 0)
        {
            if (Request->HasMode || !QgaReadString(Cursor, End, Request->Mode, ARRAYSIZE(Request->Mode)))
                return FALSE;
            Request->HasMode = TRUE;
        }
        else if (strcmp(Key, "id") == 0 && strcmp(Request->Execute, "guest-sync-delimited") == 0)
        {
            if (Request->SyncId[0] || !QgaCopyJsonValue(Cursor, End, Request->SyncId, ARRAYSIZE(Request->SyncId)))
                return FALSE;
        }
        else
        {
            return FALSE;
        }
        QgaSkipWhitespace(Cursor, End);
        if (*Cursor >= End)
            return FALSE;
        if (**Cursor == '}')
        {
            (*Cursor)++;
            return TRUE;
        }
        if (*(*Cursor)++ != ',')
            return FALSE;
        QgaSkipWhitespace(Cursor, End);
    }
}

static BOOL
QgaParseRequest(PCSTR Text, SIZE_T Length, QGA_REQUEST *Request)
{
    PCSTR Cursor = Text, End = Text + Length;
    CHAR Key[32];

    ZeroMemory(Request, sizeof(*Request));
    QgaSkipWhitespace(&Cursor, End);
    if (Cursor >= End || *Cursor++ != '{')
        return FALSE;
    for (;;)
    {
        QgaSkipWhitespace(&Cursor, End);
        if (Cursor >= End || !QgaReadString(&Cursor, End, Key, ARRAYSIZE(Key)))
            return FALSE;
        QgaSkipWhitespace(&Cursor, End);
        if (Cursor >= End || *Cursor++ != ':')
            return FALSE;
        QgaSkipWhitespace(&Cursor, End);
        if (strcmp(Key, "execute") == 0)
        {
            if (Request->Execute[0] || !QgaReadString(&Cursor, End, Request->Execute, ARRAYSIZE(Request->Execute)))
                return FALSE;
        }
        else if (strcmp(Key, "id") == 0)
        {
            if (Request->HasId || !QgaCopyJsonValue(&Cursor, End, Request->Id, ARRAYSIZE(Request->Id)))
                return FALSE;
            Request->HasId = TRUE;
        }
        else if (strcmp(Key, "arguments") == 0)
        {
            if (Request->HasArguments || !QgaParseArguments(&Cursor, End, Request))
                return FALSE;
            Request->HasArguments = TRUE;
        }
        else
        {
            return FALSE;
        }
        QgaSkipWhitespace(&Cursor, End);
        if (Cursor >= End)
            return FALSE;
        if (*Cursor == '}')
        {
            Cursor++;
            QgaSkipWhitespace(&Cursor, End);
            Request->Valid = Cursor == End && Request->Execute[0] != 0;
            return Request->Valid;
        }
        if (*Cursor++ != ',')
            return FALSE;
    }
}

static BOOL
QgaAppendId(QGA_BUFFER *Reply, QGA_REQUEST *Request)
{
    return !Request->HasId || QgaAppend(Reply, ",\"id\":%s", Request->Id);
}

static BOOL
QgaBuildError(QGA_BUFFER *Reply, QGA_REQUEST *Request, PCSTR Class, PCSTR Description)
{
    if (!QgaAppend(Reply, "{\"error\":{\"class\":\"%s\",\"desc\":", Class) ||
        !QgaAppendJsonString(Reply, Description) || !QgaAppend(Reply, "}"))
        return FALSE;
    if (!QgaAppendId(Reply, Request))
        return FALSE;
    return QgaAppend(Reply, "}\r\n");
}

static BOOL
QgaAppendInterfaces(QGA_BUFFER *Reply)
{
    IP_ADAPTER_ADDRESSES *Adapters = NULL, *Adapter;
    ULONG Size = 0, Result;
    BOOL FirstAdapter = TRUE;

    for (;;)
    {
        Result = GetAdaptersAddresses(AF_UNSPEC,
                                      GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_FRIENDLY_NAME,
                                      NULL,
                                      Adapters,
                                      &Size);
        if (Result != ERROR_BUFFER_OVERFLOW)
            break;
        HeapFree(GetProcessHeap(), 0, Adapters);
        Adapters = HeapAlloc(GetProcessHeap(), 0, Size);
        if (!Adapters)
            return FALSE;
    }
    if (Result != ERROR_SUCCESS)
    {
        HeapFree(GetProcessHeap(), 0, Adapters);
        if (Result == ERROR_NO_DATA)
            return QgaAppend(Reply, "[]");
        return FALSE;
    }
    if (!QgaAppend(Reply, "["))
    {
        HeapFree(GetProcessHeap(), 0, Adapters);
        return FALSE;
    }
    for (Adapter = Adapters; Adapter; Adapter = Adapter->Next)
    {
        IP_ADAPTER_UNICAST_ADDRESS *Unicast;
        BOOL HasAddress = FALSE, FirstAddress = TRUE;
        BOOL WasFirstAdapter = FirstAdapter;
        SIZE_T EntryStart = Reply->Length;

        if (!FirstAdapter && !QgaAppend(Reply, ","))
            goto Failure;
        FirstAdapter = FALSE;
        if (!QgaAppend(Reply, "{\"name\":" ) || !QgaAppendJsonString(Reply, Adapter->AdapterName ? Adapter->AdapterName : "") ||
            !QgaAppend(Reply, ",\"ip-addresses\":["))
            goto Failure;
        for (Unicast = Adapter->FirstUnicastAddress; Unicast; Unicast = Unicast->Next)
        {
            WCHAR Address[INET6_ADDRSTRLEN];
            CHAR AddressUtf8[INET6_ADDRSTRLEN * 4];
            ADDRESS_FAMILY Family;
            INT PrefixLength;

            if (!Unicast->Address.lpSockaddr)
                continue;
            Family = Unicast->Address.lpSockaddr->sa_family;
            if (Family != AF_INET && Family != AF_INET6)
                continue;
            if (InetNtopW(Family,
                          Family == AF_INET ? (PVOID)&((SOCKADDR_IN *)Unicast->Address.lpSockaddr)->sin_addr : (PVOID)&((SOCKADDR_IN6 *)Unicast->Address.lpSockaddr)->sin6_addr,
                          Address,
                          ARRAYSIZE(Address)) == NULL)
                continue;
            if (!WideCharToMultiByte(CP_UTF8, 0, Address, -1, AddressUtf8, sizeof(AddressUtf8), NULL, NULL))
                continue;
            if (Unicast->Length >= FIELD_OFFSET(IP_ADAPTER_UNICAST_ADDRESS, OnLinkPrefixLength) + sizeof(Unicast->OnLinkPrefixLength))
                PrefixLength = Unicast->OnLinkPrefixLength;
            else
                PrefixLength = Family == AF_INET ? 32 : 128;
            if (!FirstAddress && !QgaAppend(Reply, ","))
                goto Failure;
            if (!QgaAppend(Reply, "{\"ip-address\":") || !QgaAppendJsonString(Reply, AddressUtf8) ||
                !QgaAppend(Reply, ",\"ip-address-type\":\"%s\",\"prefix\":%d}", Family == AF_INET ? "ipv4" : "ipv6", PrefixLength))
                goto Failure;
            FirstAddress = FALSE;
            HasAddress = TRUE;
        }
        if (!QgaAppend(Reply, "]"))
            goto Failure;
        if (Adapter->PhysicalAddressLength != 0)
        {
            SIZE_T Index;
            if (!QgaAppend(Reply, ",\"hardware-address\":\""))
                goto Failure;
            for (Index = 0; Index < Adapter->PhysicalAddressLength; Index++)
            {
                if (!QgaAppend(Reply, Index ? ":%02X" : "%02X", Adapter->PhysicalAddress[Index]))
                    goto Failure;
            }
            if (!QgaAppend(Reply, "\""))
                goto Failure;
        }
        if (!QgaAppend(Reply, "}"))
            goto Failure;
        if (!HasAddress)
        {
            Reply->Length = EntryStart;
            FirstAdapter = WasFirstAdapter;
        }
    }
    HeapFree(GetProcessHeap(), 0, Adapters);
    return QgaAppend(Reply, "]");

Failure:
    HeapFree(GetProcessHeap(), 0, Adapters);
    return FALSE;
}

static BOOL
QgaEnableShutdownPrivilege(VOID)
{
    HANDLE Token;
    TOKEN_PRIVILEGES Privileges;
    LUID ShutdownLuid;
    BOOL Result;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &Token))
        return FALSE;
    if (!LookupPrivilegeValueW(NULL, SE_SHUTDOWN_NAME, &ShutdownLuid))
    {
        CloseHandle(Token);
        return FALSE;
    }
    Privileges.PrivilegeCount = 1;
    Privileges.Privileges[0].Luid = ShutdownLuid;
    Privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    Result = AdjustTokenPrivileges(Token, FALSE, &Privileges, 0, NULL, NULL);
    if (Result && GetLastError() == ERROR_NOT_ALL_ASSIGNED)
        Result = FALSE;
    CloseHandle(Token);
    return Result;
}

static BOOL
QgaExecute(QGA_REQUEST *Request, QGA_BUFFER *Reply, BOOL *NoResponse)
{
    *NoResponse = FALSE;
    if (strcmp(Request->Execute, "guest-sync-delimited") == 0)
    {
        CHAR *End;
        LONGLONG Value;
        if (!Request->HasArguments || !Request->SyncId[0] || Request->HasMode || Request->SyncId[0] == '"')
            return QgaBuildError(Reply, Request, "GenericError", "guest-sync-delimited requires an integer id");
        errno = 0;
        Value = strtoll(Request->SyncId, &End, 10);
        if (*End != 0 || errno == ERANGE || Value < 0)
            return QgaBuildError(Reply, Request, "GenericError", "guest-sync-delimited requires an integer id");
        if (!QgaAppend(Reply, "\xff{\"return\":%s", Request->SyncId) || !QgaAppendId(Reply, Request))
            return FALSE;
        return QgaAppend(Reply, "}\r\n");
    }
    if (strcmp(Request->Execute, "guest-ping") == 0)
    {
        if (Request->HasArguments && !Request->ArgumentsEmpty)
            return QgaBuildError(Reply, Request, "GenericError", "guest-ping does not accept arguments");
        if (!QgaAppend(Reply, "{\"return\":{}" ) || !QgaAppendId(Reply, Request))
            return FALSE;
        return QgaAppend(Reply, "}\r\n");
    }
    if (strcmp(Request->Execute, "guest-info") == 0)
    {
        if (Request->HasArguments && !Request->ArgumentsEmpty)
            return QgaBuildError(Reply, Request, "GenericError", "guest-info does not accept arguments");
        if (!QgaAppend(Reply, "{\"return\":{\"version\":\"LiberNT\",\"supported_commands\":["))
            return FALSE;
        if (!QgaAppend(Reply, "{\"name\":\"guest-sync-delimited\",\"enabled\":true,\"success-response\":true}," ) ||
            !QgaAppend(Reply, "{\"name\":\"guest-ping\",\"enabled\":true,\"success-response\":true}," ) ||
            !QgaAppend(Reply, "{\"name\":\"guest-info\",\"enabled\":true,\"success-response\":true}," ) ||
            !QgaAppend(Reply, "{\"name\":\"guest-network-get-interfaces\",\"enabled\":true,\"success-response\":true}," ) ||
            !QgaAppend(Reply, "{\"name\":\"guest-shutdown\",\"enabled\":true,\"success-response\":false}]}") ||
            !QgaAppendId(Reply, Request))
            return FALSE;
        return QgaAppend(Reply, "}\r\n");
    }
    if (strcmp(Request->Execute, "guest-network-get-interfaces") == 0)
    {
        if (Request->HasArguments && !Request->ArgumentsEmpty)
            return QgaBuildError(Reply, Request, "GenericError", "guest-network-get-interfaces does not accept arguments");
        if (!QgaAppend(Reply, "{\"return\":" ) || !QgaAppendInterfaces(Reply) || !QgaAppendId(Reply, Request))
            return FALSE;
        return QgaAppend(Reply, "}\r\n");
    }
    if (strcmp(Request->Execute, "guest-shutdown") == 0)
    {
        BOOL Reboot;
        if ((Request->HasArguments && !Request->ArgumentsEmpty && !Request->HasMode) ||
            (Request->HasMode && strcmp(Request->Mode, "halt") != 0 && strcmp(Request->Mode, "powerdown") != 0 && strcmp(Request->Mode, "reboot") != 0))
            return QgaBuildError(Reply, Request, "GenericError", "guest-shutdown mode must be halt, powerdown, or reboot");
        if (!QgaEnableShutdownPrivilege())
            return QgaBuildError(Reply, Request, "GenericError", "shutdown privilege is unavailable");
        Reboot = strcmp(Request->Mode, "reboot") == 0;
        if (!InitiateSystemShutdownExW(NULL,
                                       NULL,
                                       0,
                                       TRUE,
                                       Reboot,
                                       SHTDN_REASON_MAJOR_OPERATINGSYSTEM |
                                       SHTDN_REASON_MINOR_OTHER |
                                       SHTDN_REASON_FLAG_PLANNED))
            return QgaBuildError(Reply, Request, "GenericError", "the operating system rejected the shutdown request");
        *NoResponse = TRUE;
        return TRUE;
    }
    return QgaBuildError(Reply, Request, "CommandNotFound", "command is not supported by this guest agent");
}

static BOOL
QgaIo(HANDLE Port, BOOL Write, PVOID Buffer, DWORD Length)
{
    DWORD Offset = 0;

    while (Offset < Length)
    {
        OVERLAPPED Overlapped;
        HANDLE Handles[2];
        DWORD Transferred = 0;
        BOOL Result;

        ZeroMemory(&Overlapped, sizeof(Overlapped));
        Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!Overlapped.hEvent)
            return FALSE;
        Result = Write ? WriteFile(Port, (PBYTE)Buffer + Offset, Length - Offset, &Transferred, &Overlapped) :
                         ReadFile(Port, (PBYTE)Buffer + Offset, Length - Offset, &Transferred, &Overlapped);
        if (!Result && GetLastError() == ERROR_IO_PENDING)
        {
            Handles[0] = StopEvent;
            Handles[1] = Overlapped.hEvent;
            switch (WaitForMultipleObjects(ARRAYSIZE(Handles), Handles, FALSE, INFINITE))
            {
                case WAIT_OBJECT_0:
                    CancelIoEx(Port, &Overlapped);
                    GetOverlappedResult(Port, &Overlapped, &Transferred, TRUE);
                    CloseHandle(Overlapped.hEvent);
                    return FALSE;
                case WAIT_OBJECT_0 + 1:
                    Result = GetOverlappedResult(Port, &Overlapped, &Transferred, FALSE);
                    break;
                default:
                    Result = FALSE;
                    break;
            }
        }
        CloseHandle(Overlapped.hEvent);
        if (!Result || Transferred == 0)
            return FALSE;
        Offset += Transferred;
        if (!Write)
            return TRUE;
    }
    return TRUE;
}

static VOID
QgaServePort(HANDLE Port)
{
    CHAR Line[QGA_LINE_MAX];
    SIZE_T Length = 0;

    while (WaitForSingleObject(StopEvent, 0) == WAIT_TIMEOUT)
    {
        CHAR Byte;
        QGA_REQUEST Request;
        QGA_BUFFER Reply;
        BOOL NoResponse;

        if (!QgaIo(Port, FALSE, &Byte, sizeof(Byte)))
            return;
        if ((UCHAR)Byte == 0xff)
        {
            Length = 0;
            continue;
        }
        if (Byte != '\n')
        {
            if (Length + 1 >= sizeof(Line))
                return;
            Line[Length++] = Byte;
            continue;
        }
        if (Length && Line[Length - 1] == '\r')
            Length--;
        ZeroMemory(&Reply, sizeof(Reply));
        if (QgaParseRequest(Line, Length, &Request))
        {
            if (!QgaExecute(&Request, &Reply, &NoResponse))
                return;
            if (!NoResponse && !QgaIo(Port, TRUE, Reply.Data, (DWORD)Reply.Length))
                return;
            if (NoResponse)
                return;
        }
        else
        {
            ZeroMemory(&Request, sizeof(Request));
            if (!QgaBuildError(&Reply, &Request, "GenericError", "malformed request") ||
                !QgaIo(Port, TRUE, Reply.Data, (DWORD)Reply.Length))
                return;
        }
        Length = 0;
    }
}

static VOID WINAPI
QgaServiceMain(DWORD ArgumentCount, LPWSTR *Arguments)
{
    UNREFERENCED_PARAMETER(ArgumentCount);
    UNREFERENCED_PARAMETER(Arguments);

    ServiceStatusHandle = RegisterServiceCtrlHandlerExW(L"QemuGuestAgent", QgaControlHandler, NULL);
    if (!ServiceStatusHandle)
        return;
    StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!StopEvent)
    {
        QgaReportStatus(SERVICE_STOPPED, GetLastError(), 0);
        return;
    }
    QgaReportStatus(SERVICE_START_PENDING, NO_ERROR, 5000);
    QgaReportStatus(SERVICE_RUNNING, NO_ERROR, 0);
    while (WaitForSingleObject(StopEvent, 0) == WAIT_TIMEOUT)
    {
        HANDLE Port = CreateFileW(QGA_PORT_PATH,
                                  GENERIC_READ | GENERIC_WRITE,
                                  0,
                                  NULL,
                                  OPEN_EXISTING,
                                  FILE_FLAG_OVERLAPPED,
                                  NULL);
        if (Port != INVALID_HANDLE_VALUE)
        {
            QgaServePort(Port);
            CloseHandle(Port);
        }
        if (WaitForSingleObject(StopEvent, 1000) != WAIT_TIMEOUT)
            break;
    }
    CloseHandle(StopEvent);
    QgaReportStatus(SERVICE_STOPPED, NO_ERROR, 0);
}

int WINAPI
wmain(int ArgumentCount, WCHAR *Arguments[])
{
    SERVICE_TABLE_ENTRYW ServiceTable[] = {
        { (LPWSTR)L"QemuGuestAgent", QgaServiceMain },
        { NULL, NULL }
    };

    UNREFERENCED_PARAMETER(ArgumentCount);
    UNREFERENCED_PARAMETER(Arguments);
    return StartServiceCtrlDispatcherW(ServiceTable) ? 0 : (int)GetLastError();
}
