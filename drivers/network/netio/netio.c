/*
 * PROJECT:     NetIO driver
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     NT6 compatible NETIO.SYS driver: A BSD sockets like kernel
 *              internal interface for networking (TCP/IP, UDP/IP).
 * COPYRIGHT:   Copyright 2023-2025 Johannes Khoshnazar-Thoma <johannes@johannesthoma.com>
 */

/*
Copyright © 2025 Johannes Khoshnazar-Thoma <johannes@johannesthoma.com>

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the “Software”), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED “AS IS”, WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
*/

/*
 * [NETIO] NETIO.SYS driver
 *
 * This files adds the NETIO.SYS driver to ReactOS. It is not
 * feature complete (meaning some functionality is unimplemented)
 * but does its job quite good for what it originally was written
 * for (which is getting WinDRBD working on ReactOS/Windows 2003 SP2).
 *
 * The driver re-uses parts of the AFD.SYS driver, namely those
 * functions that ease communitating with the transport device
 * interface (TDI). Other than that, following features are implemented
 * and should work:
 *
 *     * TCP/IP networking: connect, listen, accept, read, write
 *     * UDP/IP networking: write
 *
 * So in a nutshell TCP/IP support is completed, UDP support is
 * partially complete and ICMP support does not exist yet.
 * In particular the listen/accept mechanism allows one to write
 * kernel side TCP servers that one can connect to via the internet.
 */

#include <ntifs.h>
#include <netiodef.h>
#include <ws2def.h>
#include <ws2ipdef.h>
#include <wsk.h>
#include <ndis.h>

/* If you want to see the DPRINT() output in your debugger,
 * remove the following line (or comment it out):
 * Note that DPRINT1() is always printed to the debugger. */
#define NDEBUG
#include <libernt/debug.h>

#include <tdi.h>
#include <tcpioctl.h>
#include <tdikrnl.h>
#include <tdiinfo.h>
#include <tdi_proto.h>
#include <tdiconn.h>

#include "wskname.h"

VOID NetioInitializeRouteNotifications(VOID);

#define TAG_NETIO 'OIEN'
#define UDP_RECEIVE_CAPACITY (MAXUSHORT - 8)
#define UDP_IPV4_PAYLOAD_MAX (UDP_RECEIVE_CAPACITY - 20)

C_ASSERT(sizeof(TDI_CMSGHDR) == sizeof(WSACMSGHDR));
C_ASSERT(TDI_CMSG_SPACE(sizeof(IN_PKTINFO)) == WSA_CMSG_SPACE(sizeof(IN_PKTINFO)));

#ifndef TAG_AFD_TDI_CONNECTION_INFORMATION
#define TAG_AFD_TDI_CONNECTION_INFORMATION 'cTfA'
#endif

/* AFD Share Flags */
#define AFD_SHARE_UNIQUE    0x0L
#define AFD_SHARE_REUSE     0x1L
#define AFD_SHARE_WILDCARD  0x2L
#define AFD_SHARE_EXCLUSIVE 0x3L

/* Function trace */
// #define FUNCTION_TRACE DPRINT1("%s() ...\n", __FUNCTION__)
#define FUNCTION_TRACE do { } while (0)

typedef struct _NETIO_WSK_CLIENT
{
    EX_RUNDOWN_REF References;
    KSPIN_LOCK ControlLock;
    ULONG Captures;
    ULONG StaticEventMask;
    BOOLEAN SocketCreated;
    BOOLEAN Deregistering;
} NETIO_WSK_CLIENT, *PNETIO_WSK_CLIENT;

typedef struct _WSK_SOCKET_INTERNAL
{
    WSK_SOCKET Socket;
    PNETIO_WSK_CLIENT Client;

    ADDRESS_FAMILY family;      /* AF_INET or AF_INET6 */
    USHORT type;                /* SOCK_DGRAM, SOCK_STREAM, ... */
    ULONG proto;                /* IPPROTO_UDP, IPPROTO_TCP */
    ULONG WskFlags;             /* WSK_FLAG_LISTEN_SOCKET, ... */
    PVOID user_context;         /* parameter for callbacks, opaque */
    UNICODE_STRING TdiName;     /* \\Devices\\Tcp, \\Devices\\Udp */

    struct sockaddr LocalAddress;
    PFILE_OBJECT LocalAddressFile;
    HANDLE LocalAddressHandle;
    KMUTEX UdpBindLock;
    ULONG RecvPktInfo;
    PFN_WSK_RECEIVE_FROM_EVENT ReceiveFromEvent;
    KEVENT StopUdpReceive;
    HANDLE UdpReceiveThread;
    EX_RUNDOWN_REF UdpSends;
    KSPIN_LOCK UdpIndicationsLock;
    LIST_ENTRY UdpIndications;
    WORK_QUEUE_ITEM CloseWorkItem;
    PIRP CloseIrp;

    struct sockaddr RemoteAddress;      /* Remember latest remote connection */
    PFILE_OBJECT RemoteAddressFile;
    HANDLE RemoteAddressHandle;

    /* Those exist for connection oriented (TCP/IP) sockets only */
    PFILE_OBJECT ConnectionFile;        /* Returned by TdiOpenConnectionEndpointFile() */
    HANDLE ConnectionHandle;            /* Returned by TdiOpenConnectionEndpointFile() */
    BOOLEAN ConnectionFileAssociated;

    /* Incoming connection callback function */
    const WSK_CLIENT_LISTEN_DISPATCH *ListenDispatch;
    UINT CallbackMask;
    ULONG StaticEventMask;

    UINT Flags;                    /* SO_REUSEADDR, ... see ws2def.h */
    LONG RefCount;                 /* See ReferenceSocket/DereferenceSocket */

    PIRP ListenIrp;	           /* must be cancelled on close */
    volatile BOOLEAN ListenCancelled;
    HANDLE ListenThreadHandle;     /* needed to restart listening */
    PKTHREAD ListenThread;
    KEVENT StartListenEvent;
    volatile BOOLEAN ListenThreadShouldRun;

    /* AcceptSocket's keep a reference on their listen sockets so
     * that the Address file will be closed only if there are no
     * open connections any more.
     */
    struct _WSK_SOCKET_INTERNAL *ListenSocket;

    WORK_QUEUE_ITEM DestroyWorkItem;
} WSK_SOCKET_INTERNAL, *PWSK_SOCKET_INTERNAL;

typedef struct _NETIO_CONTEXT
{
    PIRP UserIrp;
    PWSK_SOCKET_INTERNAL socket;
    PTDI_CONNECTION_INFORMATION TargetConnectionInfo;
    PTDI_CONNECTION_INFORMATION PeerAddrRet;
} NETIO_CONTEXT, *PNETIO_CONTEXT;

static void
ReferenceSocket(_In_ PWSK_SOCKET_INTERNAL Socket)
{
    FUNCTION_TRACE;

    InterlockedIncrement(&Socket->RefCount);
}

static void
DereferenceSocket(_In_ PWSK_SOCKET_INTERNAL Socket);

/* This function can be called several times on the same socket.
   In particular it will be called by WskClose and later by the
   DereferenceSocket() of the socket.
 */

static
void SocketShutdown(_In_ PWSK_SOCKET_INTERNAL Socket)
{
    NTSTATUS status;

    FUNCTION_TRACE;

    if (Socket->type == SOCK_DGRAM)
        KeSetEvent(&Socket->StopUdpReceive, IO_NO_INCREMENT, FALSE);

    if (Socket->UdpReceiveThread)
    {
        NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
        ZwWaitForSingleObject(Socket->UdpReceiveThread, FALSE, NULL);
        ZwClose(Socket->UdpReceiveThread);
        Socket->UdpReceiveThread = NULL;
    }

    if (Socket->type == SOCK_DGRAM)
        ExWaitForRundownProtectionRelease(&Socket->UdpSends);

    if (Socket->ListenSocket != NULL)
    {
        DereferenceSocket(Socket->ListenSocket);
        Socket->ListenSocket = NULL;
    }
    if (Socket->ListenThreadHandle != NULL)
    {
        Socket->ListenThreadShouldRun = FALSE;
        KeSetEvent(&Socket->StartListenEvent, IO_NO_INCREMENT, FALSE);
        status = KeWaitForSingleObject(Socket->ListenThread, Executive, KernelMode, FALSE, (PLARGE_INTEGER)NULL);
        if (!NT_SUCCESS(status))
        {
            DPRINT1("KeWaitForSingleObject failed with status 0x%08x!\n", status);
        }
        ObDereferenceObject(Socket->ListenThread);
        Socket->ListenThread = NULL;
        Socket->ListenThreadHandle = NULL;
    }
    if (Socket->ListenIrp != NULL)
    {
        Socket->ListenCancelled = TRUE;
        IoCancelIrp(Socket->ListenIrp);
        Socket->ListenIrp = NULL;
    }
    if (Socket->ConnectionFile != NULL)
    {
        if (Socket->ConnectionFileAssociated)
        {
            /* This fails with error STATUS_CONNECTION_ACTIVE on Windows 2003 */
            status = TdiDisassociateAddressFile(Socket->ConnectionFile);
            if (!NT_SUCCESS(status))
            {
                DPRINT1("Warning: TdiDisassociateAddressFile returned status %08x\n", status);
            }
            Socket->ConnectionFileAssociated = FALSE;
        }
        ObDereferenceObject(Socket->ConnectionFile);
        Socket->ConnectionFile = NULL;
    }
    if (Socket->ConnectionHandle != NULL)
    {
        ZwClose(Socket->ConnectionHandle);
        Socket->ConnectionHandle = NULL;
    }
}

static VOID NTAPI
SocketDestroy(_In_ PVOID Context)
{
    PWSK_SOCKET_INTERNAL Socket = Context;

    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    NT_ASSERT(Socket->RefCount == 0);
    SocketShutdown(Socket);
    NT_ASSERT(Socket->type != SOCK_DGRAM || IsListEmpty(&Socket->UdpIndications));

    /* Especially listen sockets must keep the LocalAddressFile
     * open when being closed and there are still accepted sockets
     * somewhere. Else the accepted socket I/O will fail with
     * STATUS_INVALID_DEVICE_STATE. So do not close the
     * address file in Shutdown only close it here when all AcceptSockets
     * are gone (AcceptSockets hold a reference to the listen socket).
     */

    if (Socket->LocalAddressFile != NULL)
    {
        ObDereferenceObject(Socket->LocalAddressFile);
        Socket->LocalAddressFile = NULL;
    }
    if (Socket->LocalAddressHandle != NULL)
    {
        ZwClose(Socket->LocalAddressHandle);
        Socket->LocalAddressHandle = NULL;
    }
    if (Socket->Client)
        ExReleaseRundownProtection(&Socket->Client->References);
    ExFreePoolWithTag(Socket, TAG_NETIO);
}

static void
DereferenceSocket(_In_ PWSK_SOCKET_INTERNAL Socket)
{
    LONG References = InterlockedDecrement(&Socket->RefCount);

    NT_ASSERT(References >= 0);
    if (References != 0)
        return;

    if (KeGetCurrentIrql() == PASSIVE_LEVEL)
        SocketDestroy(Socket);
    else
    {
        ExInitializeWorkItem(&Socket->DestroyWorkItem, SocketDestroy, Socket);
        ExQueueWorkItem(&Socket->DestroyWorkItem, DelayedWorkQueue);
    }
}

NTSTATUS
WfpCreateDevice(
    _In_ PDRIVER_OBJECT DriverObject);

NTSTATUS NTAPI
DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    NTSTATUS Status;

    FUNCTION_TRACE;

    NetioInitializeRouteNotifications();

    Status = WfpCreateDevice(DriverObject);
    if (!NT_SUCCESS(Status))
        return Status;

    return WskNameCreateDevice(DriverObject);
}

static NTSTATUS WSKAPI
WskSocket(
    _In_ PWSK_CLIENT Client,
    _In_ ADDRESS_FAMILY AddressFamily,
    _In_ USHORT SocketType,
    _In_ ULONG Protocol,
    _In_ ULONG Flags,
    _In_opt_ PVOID SocketContext,
    _In_opt_ const VOID * Dispatch,
    _In_opt_ PEPROCESS OwningProcess,
    _In_opt_ PETHREAD OwningThread,
    _In_opt_ PSECURITY_DESCRIPTOR SecurityDescriptor,
    _Inout_ PIRP Irp);

static NTSTATUS NTAPI
NetioComplete(_In_ PDEVICE_OBJECT DeviceObject, _In_ PIRP Irp, _In_ PVOID ContextParam)
{
    PNETIO_CONTEXT Context = (PNETIO_CONTEXT)ContextParam;
    PIRP UserIrp = Context->UserIrp;

    FUNCTION_TRACE;

    if (Irp->IoStatus.Status != STATUS_CANCELLED)
    {
        UserIrp->IoStatus.Status = Irp->IoStatus.Status;
        UserIrp->IoStatus.Information = Irp->IoStatus.Information;
    }

    if (Context->PeerAddrRet != NULL)
    {
        PSOCKADDR RemoteAddress =
            (PSOCKADDR)(&((PTRANSPORT_ADDRESS)Context->PeerAddrRet->RemoteAddress)->Address[0].AddressType);

        memcpy(&Context->socket->RemoteAddress, RemoteAddress, sizeof(Context->socket->RemoteAddress));
    }
    if (Irp->IoStatus.Status != STATUS_CANCELLED)
    {
        IoCompleteRequest(UserIrp, IO_NETWORK_INCREMENT);
    }

    DereferenceSocket(Context->socket);
    if (Context->TargetConnectionInfo != NULL)
    {
        ExFreePoolWithTag(Context->TargetConnectionInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);
    }
    if (Context->PeerAddrRet != NULL)
    {
        ExFreePoolWithTag(Context->PeerAddrRet, TAG_AFD_TDI_CONNECTION_INFORMATION);
    }
    ExFreePoolWithTag(Context, TAG_NETIO);

    return STATUS_SUCCESS;
}

typedef struct _LISTEN_CONTEXT
{
    PWSK_SOCKET_INTERNAL ListenSocket;
    PWSK_SOCKET_INTERNAL AcceptSocket;
    PTDI_CONNECTION_INFORMATION RequestConnectionInfo, ReturnConnectionInfo;
    WORK_QUEUE_ITEM WorkItem;
    SOCKADDR_IN LocalAddress;
    PSOCKADDR RemoteAddress;
    BOOLEAN Requeue;
} LISTEN_CONTEXT, *PLISTEN_CONTEXT;

static NTSTATUS NTAPI
CompletionFireEvent(_In_ PDEVICE_OBJECT DeviceObject, _In_ PIRP Irp, _In_ PVOID Context)
{
    PKEVENT Event = (PKEVENT)Context;

    FUNCTION_TRACE;

    KeSetEvent(Event, IO_NO_INCREMENT, FALSE);

    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS CreateSocket(
    _In_ ADDRESS_FAMILY AddressFamily,
    _In_ USHORT SocketType,
    _In_ ULONG Protocol,
    _In_ ULONG Flags,
    _Outptr_ PWSK_SOCKET_INTERNAL *TheSocket)
{
    PIRP NewSocketIrp;
    KEVENT CompletionEvent;
    NTSTATUS Status;

    FUNCTION_TRACE;

    NewSocketIrp = IoAllocateIrp(1, FALSE);
    if (NewSocketIrp == NULL)
    {
        DPRINT1("Out of memory?\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    KeInitializeEvent(&CompletionEvent, NotificationEvent, FALSE);
    IoSetCompletionRoutine(NewSocketIrp, CompletionFireEvent, &CompletionEvent, TRUE, TRUE, TRUE);
    NewSocketIrp->Tail.Overlay.Thread = PsGetCurrentThread();

    Status = WskSocket(NULL, AddressFamily, SocketType, Protocol, Flags,
        NULL, NULL, NULL, NULL, NULL, NewSocketIrp);

    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&CompletionEvent, Executive, KernelMode, FALSE, NULL);
        Status = NewSocketIrp->IoStatus.Status;
    }

    if (NT_SUCCESS(Status))
    {
        *TheSocket = (PWSK_SOCKET_INTERNAL)NewSocketIrp->IoStatus.Information;
    }

    IoFreeIrp(NewSocketIrp);
    return Status;
}

static void QueueListening(_In_ PWSK_SOCKET_INTERNAL ListenSocket)
{
    FUNCTION_TRACE;

    KeSetEvent(&ListenSocket->StartListenEvent, IO_NO_INCREMENT, FALSE);
}

static NTSTATUS QueryLocalAddress(
    _In_ PFILE_OBJECT FileObject,
    _Out_ PSOCKADDR_IN LocalAddress)
{
    ULONG BufferSize =
        FIELD_OFFSET(TDI_ADDRESS_INFO, Address.Address[0].Address) + sizeof(TDI_ADDRESS_IP);
    PTDI_ADDRESS_INFO AddressInfo;
    PTDI_ADDRESS_IP TdiAddress;
    PMDL Mdl;
    NTSTATUS Status;

    AddressInfo = ExAllocatePoolZero(NonPagedPoolNx, BufferSize, TAG_NETIO);
    if (!AddressInfo)
        return STATUS_INSUFFICIENT_RESOURCES;

    Mdl = IoAllocateMdl(AddressInfo, BufferSize, FALSE, FALSE, NULL);
    if (!Mdl)
    {
        ExFreePoolWithTag(AddressInfo, TAG_NETIO);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = STATUS_SUCCESS;
    _SEH2_TRY
    {
        MmProbeAndLockPages(Mdl, KernelMode, IoModifyAccess);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    if (!NT_SUCCESS(Status))
    {
        IoFreeMdl(Mdl);
        ExFreePoolWithTag(AddressInfo, TAG_NETIO);
        return Status;
    }

    Status = TdiQueryInformation(FileObject, TDI_QUERY_ADDRESS_INFO, Mdl);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(AddressInfo, TAG_NETIO);
        return Status;
    }

    if (AddressInfo->Address.TAAddressCount != 1 ||
        AddressInfo->Address.Address[0].AddressType != TDI_ADDRESS_TYPE_IP ||
        AddressInfo->Address.Address[0].AddressLength != sizeof(TDI_ADDRESS_IP))
    {
        Status = STATUS_INVALID_ADDRESS;
    }
    else
    {
        TdiAddress = (PTDI_ADDRESS_IP)AddressInfo->Address.Address[0].Address;
        RtlZeroMemory(LocalAddress, sizeof(*LocalAddress));
        LocalAddress->sin_family = AF_INET;
        LocalAddress->sin_port = TdiAddress->sin_port;
        LocalAddress->sin_addr.s_addr = TdiAddress->in_addr;
    }

    ExFreePoolWithTag(AddressInfo, TAG_NETIO);
    return Status;
}

static VOID NTAPI ListenEventWorker(_In_ PVOID Context)
{
    PLISTEN_CONTEXT ListenContext = Context;
    PWSK_SOCKET_INTERNAL ListenSocket = ListenContext->ListenSocket;
    PWSK_SOCKET_INTERNAL AcceptSocket = ListenContext->AcceptSocket;
    PWSK_CLIENT_LISTEN_DISPATCH ListenDispatch =
        (PWSK_CLIENT_LISTEN_DISPATCH)ListenSocket->ListenDispatch;
    PSOCKADDR RemoteAddress = ListenContext->RemoteAddress;
    PVOID AcceptSocketContext;
    const WSK_CLIENT_CONNECTION_DISPATCH *AcceptSocketDispatch;
    BOOLEAN Accepted = FALSE;
    NTSTATUS Status;

    Status = QueryLocalAddress(AcceptSocket->ConnectionFile, &ListenContext->LocalAddress);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("QueryAcceptedLocalAddress failed with status 0x%08x\n", Status);
    }
    else
    {
        memcpy(&AcceptSocket->LocalAddress, &ListenContext->LocalAddress, sizeof(AcceptSocket->LocalAddress));
        memcpy(&AcceptSocket->RemoteAddress, RemoteAddress, sizeof(AcceptSocket->RemoteAddress));
        Status = ListenDispatch->WskAcceptEvent(ListenSocket->user_context,
                                                0,
                                                (PSOCKADDR)&ListenContext->LocalAddress,
                                                RemoteAddress,
                                                &AcceptSocket->Socket,
                                                &AcceptSocketContext,
                                                &AcceptSocketDispatch);
        if (NT_SUCCESS(Status))
            Accepted = TRUE;
        else
            DPRINT1("ListenDispatch->WskAcceptEvent failed with status 0x%08x\n", Status);
    }

    if (!Accepted)
        DereferenceSocket(AcceptSocket);

    if (ListenContext->Requeue)
        QueueListening(ListenSocket);

    DereferenceSocket(AcceptSocket);
    DereferenceSocket(ListenSocket);

    ExFreePoolWithTag(ListenContext->ReturnConnectionInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);
    ExFreePoolWithTag(ListenContext->RequestConnectionInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);
    ExFreePoolWithTag(ListenContext, TAG_NETIO);
}

static NTSTATUS NTAPI
ListenComplete(_In_ PDEVICE_OBJECT DeviceObject, _In_ PIRP Irp, _In_ PVOID Context)
{
    PLISTEN_CONTEXT ListenContext = (PLISTEN_CONTEXT)Context;
    PWSK_SOCKET_INTERNAL ListenSocket = ListenContext->ListenSocket;
    PWSK_SOCKET_INTERNAL AcceptSocket = ListenContext->AcceptSocket;
    PWSK_CLIENT_LISTEN_DISPATCH ListenDispatch =
        (PWSK_CLIENT_LISTEN_DISPATCH)ListenSocket->ListenDispatch;
    BOOLEAN Requeue = Irp->PendingReturned || NT_SUCCESS(Irp->IoStatus.Status);

    /* A PTRANSPORT_ADDRESS address field has an additional
     * AddressLength field so the struct sockaddr_in starts
     * at the AddressType (the address family, 2 for AF_INET)
     * field.
     */
    ListenContext->RemoteAddress =
        (PSOCKADDR)(&((PTRANSPORT_ADDRESS)ListenContext->ReturnConnectionInfo->RemoteAddress)->Address[0].AddressType);

    FUNCTION_TRACE;

    if (ListenSocket->CallbackMask & WSK_EVENT_ACCEPT &&
        ListenDispatch->WskAcceptEvent != NULL &&
        ListenSocket->ListenIrp != NULL &&
        !ListenSocket->ListenCancelled &&
        Irp->IoStatus.Status != STATUS_CANCELLED)
    {
        ListenSocket->ListenIrp = NULL;

        ListenContext->Requeue = Requeue;
        ExInitializeWorkItem(&ListenContext->WorkItem, ListenEventWorker, ListenContext);
        ExQueueWorkItem(&ListenContext->WorkItem, DelayedWorkQueue);
        return STATUS_SUCCESS;
    }
    else
    {
        DereferenceSocket(AcceptSocket);	/* close the AcceptSocket */
    }
    ListenSocket->ListenIrp = NULL;

    DereferenceSocket(AcceptSocket);
    DereferenceSocket(ListenSocket);

    ExFreePoolWithTag(ListenContext->ReturnConnectionInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);
    ExFreePoolWithTag(ListenContext->RequestConnectionInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);
    ExFreePoolWithTag(ListenContext, TAG_NETIO);

    /* And wait for the next incoming connection.
     * This is done in a separate thread at IRQL = PASSIVE_LEVEL
     */

    if (Requeue)
        QueueListening(ListenSocket);

    return STATUS_SUCCESS;
}

static NTSTATUS
StartListening(_In_ PWSK_SOCKET_INTERNAL ListenSocket)
{
    PIRP tdiIrp;
    NTSTATUS status;
    PLISTEN_CONTEXT lc;
    PWSK_SOCKET_INTERNAL AcceptSocket;

    FUNCTION_TRACE;

    if (ListenSocket->LocalAddressHandle == NULL)
    {
        DPRINT1("LocalAddressHandle is not set, need to bind your socket before listening\n");
        return STATUS_INVALID_PARAMETER;
    }

    status = CreateSocket(ListenSocket->family, ListenSocket->type, ListenSocket->proto, WSK_FLAG_CONNECTION_SOCKET, &AcceptSocket);
    if (!NT_SUCCESS(status))
    {
        DPRINT1("Could not create AcceptSocket, status is 0x%08x\n", status);
        return status;
    }
    AcceptSocket->ListenSocket = ListenSocket;
    /* Dereferenced when the AcceptSocket is closed */
    ReferenceSocket(AcceptSocket->ListenSocket);

    status = STATUS_INSUFFICIENT_RESOURCES;
    lc = ExAllocatePoolUninitialized(NonPagedPool, sizeof(*lc), TAG_NETIO);
    if (lc == NULL)
    {
        goto err_out_free_accept_socket;
    }
    lc->ListenSocket = ListenSocket;
    lc->AcceptSocket = AcceptSocket;

    tdiIrp = NULL;

    status = TdiAssociateAddressFile(ListenSocket->LocalAddressHandle, AcceptSocket->ConnectionFile);
    if (!NT_SUCCESS(status))
    {
        goto err_out_free_lc;
    }
    AcceptSocket->ConnectionFileAssociated = TRUE;

    lc->RequestConnectionInfo = NULL;
    TdiBuildNullConnectionInfo(&lc->RequestConnectionInfo, TDI_ADDRESS_TYPE_IP);
    if (lc->RequestConnectionInfo == NULL)
    {
        goto err_out_free_lc_and_disassociate;
    }
    lc->RequestConnectionInfo->OptionsLength = 0;

    lc->ReturnConnectionInfo = NULL;
    TdiBuildNullConnectionInfo(&lc->ReturnConnectionInfo, TDI_ADDRESS_TYPE_IP);
    if (lc->ReturnConnectionInfo == NULL)
    {
        goto err_out_free_lc_and_req_conn_info;
    }
    lc->ReturnConnectionInfo->OptionsLength = 0;

    ReferenceSocket(ListenSocket);
    ReferenceSocket(AcceptSocket);

    ListenSocket->ListenCancelled = FALSE;
    /* pass the ConnectionFile from accept socket, not from ListenSocket ... */
    status = TdiListen(&tdiIrp, AcceptSocket->ConnectionFile, &lc->RequestConnectionInfo, &lc->ReturnConnectionInfo, ListenComplete, lc);

    if (tdiIrp == NULL)
    {
        ExFreePoolWithTag(lc->ReturnConnectionInfo, TAG_NETIO);
        DereferenceSocket(ListenSocket);
        DereferenceSocket(AcceptSocket);
        goto err_out_free_lc_and_req_conn_info;
    }
    if (status == STATUS_PENDING)
        ListenSocket->ListenIrp = tdiIrp;

    return STATUS_PENDING;

err_out_free_lc_and_req_conn_info:
    ExFreePoolWithTag(lc->RequestConnectionInfo, TAG_NETIO);

err_out_free_lc_and_disassociate:
    status = TdiDisassociateAddressFile(AcceptSocket->ConnectionFile);
    if (!NT_SUCCESS(status))
    {
        DPRINT1("Warning: TdiDisassociateAddressFile returned status %08x\n", status);
    }
    AcceptSocket->ConnectionFileAssociated = FALSE;

err_out_free_lc:
    ExFreePoolWithTag(lc, TAG_NETIO);

err_out_free_accept_socket:
    DereferenceSocket(AcceptSocket);

    return status;
}

static VOID NTAPI RequeueListenThread(_In_ PVOID p)
{
    PWSK_SOCKET_INTERNAL ListenSocket = (PWSK_SOCKET_INTERNAL)p;
    NTSTATUS status;

    FUNCTION_TRACE;

    while (ListenSocket->ListenThreadShouldRun)
    {
        status = KeWaitForSingleObject(&ListenSocket->StartListenEvent, Executive, KernelMode, FALSE, NULL);
        if (!NT_SUCCESS(status))
        {
            DPRINT1("KeWaitForSingleObject failed with status 0x%08x!\n", status);
        }
        if (!ListenSocket->ListenThreadShouldRun)
        {
            break;
        }
        StartListening(ListenSocket);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

typedef union _UDP_CONTROL_BUFFER
{
    WSACMSGHDR Header;
    UCHAR Bytes[WSA_CMSG_SPACE(sizeof(IN_PKTINFO))];
} UDP_CONTROL_BUFFER;

typedef struct _UDP_INDICATION
{
    WSK_DATAGRAM_INDICATION Public;
    LIST_ENTRY Entry;
    LONG References;
    PMDL Mdl;
    SOCKADDR_IN Remote;
    UDP_CONTROL_BUFFER Control;
    UCHAR Data[ANYSIZE_ARRAY];
} UDP_INDICATION;

typedef struct _UDP_RECEIVER
{
    PWSK_SOCKET_INTERNAL Socket;
    PDEVICE_OBJECT Device;
    PIRP Irp;
    PMDL Mdl;
    UCHAR Data[UDP_RECEIVE_CAPACITY];
} UDP_RECEIVER;

static VOID
DereferenceUdpIndication(_In_ UDP_INDICATION *Indication)
{
    LONG References = InterlockedDecrement(&Indication->References);

    NT_ASSERT(References >= 0);
    if (!References)
    {
        IoFreeMdl(Indication->Mdl);
        ExFreePoolWithTag(Indication, TAG_NETIO);
    }
}

static UDP_INDICATION *
RemoveUdpIndication(_In_ PWSK_SOCKET_INTERNAL Socket, _In_ const WSK_DATAGRAM_INDICATION *Public)
{
    KIRQL OldIrql;
    UDP_INDICATION *Result = NULL;

    KeAcquireSpinLock(&Socket->UdpIndicationsLock, &OldIrql);
    for (PLIST_ENTRY Entry = Socket->UdpIndications.Flink; Entry != &Socket->UdpIndications; Entry = Entry->Flink)
    {
        UDP_INDICATION *Indication = CONTAINING_RECORD(Entry, UDP_INDICATION, Entry);

        if (&Indication->Public == Public)
        {
            RemoveEntryList(Entry);
            Result = Indication;
            break;
        }
    }
    KeReleaseSpinLock(&Socket->UdpIndicationsLock, OldIrql);
    return Result;
}

static VOID
IndicateUdpDatagram(_In_ const UDP_RECEIVER *Receiver, _In_ const TA_IP_ADDRESS *Remote,
                    _In_ const UDP_CONTROL_BUFFER *Control, ULONG ControlLength, ULONG Length)
{
    PWSK_SOCKET_INTERNAL Socket = Receiver->Socket;
    UDP_INDICATION *Indication;
    KIRQL OldIrql;
    NTSTATUS Status;

    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    if (Length > UDP_RECEIVE_CAPACITY || ControlLength > sizeof(Control->Bytes) ||
        Remote->TAAddressCount != 1 || Remote->Address[0].AddressType != TDI_ADDRESS_TYPE_IP ||
        Remote->Address[0].AddressLength != sizeof(TDI_ADDRESS_IP))
        return;

    Indication = ExAllocatePoolZero(NonPagedPoolNx, FIELD_OFFSET(UDP_INDICATION, Data) + max(Length, 1),
                                     TAG_NETIO);
    if (!Indication)
        return;
    Indication->Mdl = IoAllocateMdl(Indication->Data, max(Length, 1), FALSE, FALSE, NULL);
    if (!Indication->Mdl)
    {
        ExFreePoolWithTag(Indication, TAG_NETIO);
        return;
    }
    MmBuildMdlForNonPagedPool(Indication->Mdl);
    RtlCopyMemory(Indication->Data, Receiver->Data, Length);
    Indication->Remote.sin_family = AF_INET;
    Indication->Remote.sin_port = Remote->Address[0].Address[0].sin_port;
    Indication->Remote.sin_addr.s_addr = Remote->Address[0].Address[0].in_addr;
    Indication->Public.RemoteAddress = (PSOCKADDR)&Indication->Remote;
    Indication->Public.Buffer.Mdl = Indication->Mdl;
    Indication->Public.Buffer.Length = Length;
    if (ControlLength)
    {
        RtlCopyMemory(Indication->Control.Bytes, Control->Bytes, ControlLength);
        Indication->Public.ControlInfo = &Indication->Control.Header;
        Indication->Public.ControlInfoLength = ControlLength;
    }

    Indication->References = 2;
    KeAcquireSpinLock(&Socket->UdpIndicationsLock, &OldIrql);
    InsertTailList(&Socket->UdpIndications, &Indication->Entry);
    KeReleaseSpinLock(&Socket->UdpIndicationsLock, OldIrql);
    Status = Socket->ReceiveFromEvent(Socket->user_context, 0, &Indication->Public);
    if (Status != STATUS_PENDING && RemoveUdpIndication(Socket, &Indication->Public))
        DereferenceUdpIndication(Indication);
    DereferenceUdpIndication(Indication);
}

static VOID NTAPI
UdpReceiveWorker(_In_ PVOID Context)
{
    UDP_RECEIVER *Receiver = Context;
    PWSK_SOCKET_INTERNAL Socket = Receiver->Socket;
    TA_IP_ADDRESS Remote;
    UDP_CONTROL_BUFFER Control;
    TDI_CONNECTION_INFORMATION Filter = {0};
    TDI_CONNECTION_INFORMATION Reply;
    KEVENT Done;
    PVOID Events[] = { &Socket->StopUdpReceive, &Done };
    PIRP Irp = Receiver->Irp;
    NTSTATUS Status;

    KeInitializeEvent(&Done, NotificationEvent, FALSE);
    while (!KeReadStateEvent(&Socket->StopUdpReceive))
    {
        RtlZeroMemory(&Remote, sizeof(Remote));
        RtlZeroMemory(&Control, sizeof(Control));
        RtlZeroMemory(&Reply, sizeof(Reply));
        Reply.RemoteAddress = &Remote;
        Reply.RemoteAddressLength = sizeof(Remote);
        Reply.Options = Control.Bytes;
        Reply.OptionsLength = sizeof(Control.Bytes);
        KeClearEvent(&Done);
        IoReuseIrp(Irp, STATUS_PENDING);
        Irp->Tail.Overlay.Thread = PsGetCurrentThread();
        TdiBuildReceiveDatagram(Irp, Receiver->Device, Socket->LocalAddressFile, CompletionFireEvent,
                                &Done, Receiver->Mdl, sizeof(Receiver->Data), &Filter, &Reply, TDI_RECEIVE_NORMAL);
        IoCallDriver(Receiver->Device, Irp);

        Status = KeWaitForMultipleObjects(RTL_NUMBER_OF(Events), Events, WaitAny, Executive,
                                          KernelMode, FALSE, NULL, NULL);
        if (Status == STATUS_WAIT_0)
        {
            if (!KeReadStateEvent(&Done))
                IoCancelIrp(Irp);
            KeWaitForSingleObject(&Done, Executive, KernelMode, FALSE, NULL);
            break;
        }
        NT_ASSERT(Status == STATUS_WAIT_1);
        Status = Irp->IoStatus.Status;
        if (Status == STATUS_SUCCESS)
        {
            if (Irp->IoStatus.Information <= sizeof(Receiver->Data))
                IndicateUdpDatagram(Receiver, &Remote, &Control, Reply.OptionsLength, (ULONG)Irp->IoStatus.Information);
        }
        else if (Status != STATUS_BUFFER_OVERFLOW && Status != STATUS_PORT_UNREACHABLE)
        {
            if (!KeReadStateEvent(&Socket->StopUdpReceive))
                Socket->ReceiveFromEvent(Socket->user_context, 0, NULL);
            break;
        }
    }
    IoFreeIrp(Receiver->Irp);
    IoFreeMdl(Receiver->Mdl);
    ExFreePoolWithTag(Receiver, TAG_NETIO);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS
StartUdpReceiver(_Inout_ PWSK_SOCKET_INTERNAL Socket)
{
    OBJECT_ATTRIBUTES Attributes;
    UDP_RECEIVER *Receiver;
    NTSTATUS Status = STATUS_INSUFFICIENT_RESOURCES;

    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    NT_ASSERT(Socket->LocalAddressFile && Socket->ReceiveFromEvent && !Socket->UdpReceiveThread);
    Receiver = ExAllocatePoolZero(NonPagedPoolNx, sizeof(*Receiver), TAG_NETIO);
    if (!Receiver)
        return Status;
    Receiver->Socket = Socket;
    Receiver->Device = IoGetRelatedDeviceObject(Socket->LocalAddressFile);
    Receiver->Irp = IoAllocateIrp(Receiver->Device->StackSize, FALSE);
    Receiver->Mdl = IoAllocateMdl(Receiver->Data, sizeof(Receiver->Data), FALSE, FALSE, NULL);
    if (Receiver->Irp && Receiver->Mdl)
    {
        MmBuildMdlForNonPagedPool(Receiver->Mdl);
        InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        Status = PsCreateSystemThread(&Socket->UdpReceiveThread, SYNCHRONIZE, &Attributes, NULL, NULL,
                                      UdpReceiveWorker, Receiver);
        if (NT_SUCCESS(Status))
            return Status;
    }
    if (Receiver->Irp)
        IoFreeIrp(Receiver->Irp);
    if (Receiver->Mdl)
        IoFreeMdl(Receiver->Mdl);
    ExFreePoolWithTag(Receiver, TAG_NETIO);
    return Status;
}

static NTSTATUS
SetUdpPacketInfo(_Inout_ PWSK_SOCKET_INTERNAL Socket, ULONG Enable)
{
    NTSTATUS Status = STATUS_SUCCESS;

    if (Socket->type != SOCK_DGRAM || Socket->family != AF_INET)
        return STATUS_NOT_SUPPORTED;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;

    KeWaitForSingleObject(&Socket->UdpBindLock, Executive, KernelMode, FALSE, NULL);
    if (Socket->LocalAddressFile)
        Status = TdiSetInformationEx(Socket->LocalAddressFile, CL_TL_ENTITY, 0, INFO_CLASS_PROTOCOL,
                                     INFO_TYPE_ADDRESS_OBJECT, AO_OPTION_IP_PKTINFO, &Enable, sizeof(Enable));
    if (NT_SUCCESS(Status))
        Socket->RecvPktInfo = Enable;
    KeReleaseMutex(&Socket->UdpBindLock, FALSE);
    return Status;
}

static NTSTATUS WSKAPI
WskControlSocket(
    _In_ PWSK_SOCKET SocketParam,
    _In_ WSK_CONTROL_SOCKET_TYPE RequestType,
    _In_ ULONG ControlCode,
    _In_ ULONG Level,
    _In_ SIZE_T InputSize,
    _In_reads_bytes_opt_(InputSize) PVOID InputBuffer,
    _In_ SIZE_T OutputSize,
    _Out_writes_bytes_opt_(OutputSize) PVOID OutputBuffer,
    _Out_opt_ SIZE_T * OutputSizeReturned,
    _Inout_opt_ PIRP Irp)
{
    PWSK_SOCKET_INTERNAL Socket = CONTAINING_RECORD(SocketParam, WSK_SOCKET_INTERNAL, Socket);
    NTSTATUS status = STATUS_NOT_IMPLEMENTED;

    FUNCTION_TRACE;

    if (Socket == NULL)
    {
        status = STATUS_INVALID_PARAMETER;
        goto err_out;
    }
    if (Irp)
        IoSetNextIrpStackLocation(Irp);

    switch (RequestType)
    {
        case WskSetOption:
            switch (Level)
            {
                case IPPROTO_IP:
                    if (ControlCode == IP_PKTINFO)
                    {
                        ULONG Enable;

                        if (!InputBuffer || InputSize != sizeof(Enable))
                        {
                            status = STATUS_INVALID_PARAMETER;
                            break;
                        }
                        RtlCopyMemory(&Enable, InputBuffer, sizeof(Enable));
                        status = SetUdpPacketInfo(Socket, Enable != 0);
                    }
                    break;

                case SOL_SOCKET:
                    switch (ControlCode)
                    {
                        case SO_REUSEADDR:     /* add more supported flags here */
                            if (InputBuffer == NULL)
                            {
                                DPRINT1("WskControlSocket: Need an InputBuffer for this operation\n");
                                status = STATUS_INVALID_PARAMETER;
                                break;
                            }
                            if (InputSize < sizeof(UINT))
                            {
                                DPRINT1("WskControlSocket: InputBuffer too small for this operation\n");
                                status = STATUS_INVALID_PARAMETER;
                                break;
                            }
                            UINT enable = *(PUINT)InputBuffer;
                            if (enable != 0)
                            {
                                Socket->Flags |= ControlCode;
                            }
                            else
                            {
                                Socket->Flags &= ~ControlCode;
                            }
                            status = STATUS_SUCCESS;
                            break;

                            /* Windows specific. This sets the mask for callback functions. */
                        case SO_WSK_EVENT_CALLBACK:
                            if (InputBuffer == NULL)
                            {
                                DPRINT1("WskControlSocket: Need an InputBuffer for this operation\n");
                                status = STATUS_INVALID_PARAMETER;
                                break;
                            }
                            if (InputSize < sizeof(WSK_EVENT_CALLBACK_CONTROL))
                            {
                                DPRINT1("WskControlSocket: InputBuffer too small for this operation\n");
                                status = STATUS_INVALID_PARAMETER;
                                break;
                            }
                            PWSK_EVENT_CALLBACK_CONTROL Control = (WSK_EVENT_CALLBACK_CONTROL *)InputBuffer;

                            if (Control->EventMask & Socket->StaticEventMask)
                            {
                                status = STATUS_INVALID_PARAMETER;
                                break;
                            }
                            if (((Socket->CallbackMask & WSK_EVENT_ACCEPT) == 0) &&
                                ((Control->EventMask & WSK_EVENT_ACCEPT) == WSK_EVENT_ACCEPT))
                            {
                                Socket->CallbackMask = Socket->StaticEventMask | Control->EventMask;
                                QueueListening(Socket);
                            }
                            else
                            {
                                Socket->CallbackMask = Socket->StaticEventMask | Control->EventMask;
                            }

                            status = STATUS_SUCCESS;
                            break;

                        default:
                            DPRINT1("WskControlSocket: ControlCode %d Not implemented\n", ControlCode);
                    }
                    break;
                default:
                    DPRINT1("WskControlSocket: Level %d Not implemented\n", Level);
            }
            break;

        case WskGetOption:
        case WskIoctl:
        default:
            DPRINT1("WskControlSocket: Option %d Not implemented\n", RequestType);
    }

err_out:
    if (Irp)
    {
        Irp->IoStatus.Status = status;
        IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
        return STATUS_PENDING;
    }
    return status;
}

static VOID NTAPI
CloseUdpSocketWorker(_In_ PVOID Context)
{
    PWSK_SOCKET_INTERNAL Socket = Context;
    PIRP Irp = Socket->CloseIrp;

    SocketShutdown(Socket);
    DereferenceSocket(Socket);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
}

static NTSTATUS WSKAPI
WskCloseSocket(_In_ PWSK_SOCKET SocketParam, _Inout_ PIRP Irp)
{
    NTSTATUS status = STATUS_SUCCESS;
    PWSK_SOCKET_INTERNAL Socket = CONTAINING_RECORD(SocketParam, WSK_SOCKET_INTERNAL, Socket);

    IoSetNextIrpStackLocation(Irp);

    if (Socket->type == SOCK_DGRAM)
    {
        Socket->CloseIrp = Irp;
        IoMarkIrpPending(Irp);
        KeSetEvent(&Socket->StopUdpReceive, IO_NO_INCREMENT, FALSE);
        ExInitializeWorkItem(&Socket->CloseWorkItem, CloseUdpSocketWorker, Socket);
        ExQueueWorkItem(&Socket->CloseWorkItem, CriticalWorkQueue);
        return STATUS_PENDING;
    }

    /* There might be a reference from (for example) a pending
     * receive. Shutdown the socket here explicitly. We expect
     * all pending I/O operations to be cancelled, then.
     */

    SocketShutdown(Socket);
    DereferenceSocket(Socket);

    Irp->IoStatus.Status = status;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);

    return STATUS_PENDING;
}

static PTRANSPORT_ADDRESS
TdiTransportAddressFromSocketAddress(_In_ PSOCKADDR SocketAddress)
{
    PTRANSPORT_ADDRESS ta;
    ULONG Size;

    Size = FIELD_OFFSET(TRANSPORT_ADDRESS, Address) +
           FIELD_OFFSET(TA_ADDRESS, Address[sizeof(SocketAddress->sa_data)]);

    ta = ExAllocatePoolUninitialized(NonPagedPool, Size, TAG_NETIO);
    if (ta == NULL)
    {
        DPRINT1("TdiTransportAddressFromSocketAddress: Out of memory\n");
        return NULL;
    }

    ta->TAAddressCount = 1;
    ta->Address[0].AddressLength = sizeof(SocketAddress->sa_data);
    ta->Address[0].AddressType = TDI_ADDRESS_TYPE_IP;	/* AF_INET */

    memcpy(&ta->Address[0].Address[0], &SocketAddress->sa_data, ta->Address[0].AddressLength);

    return ta;
}

static PTDI_CONNECTION_INFORMATION
TdiConnectionInfoFromSocketAddress(_In_ PSOCKADDR SocketAddress)
{
    PTRANSPORT_ADDRESS TargetAddress;
    PTDI_CONNECTION_INFORMATION ConnectionInformation = NULL;
    NTSTATUS status;

    TargetAddress = TdiTransportAddressFromSocketAddress(SocketAddress);
    if (TargetAddress == NULL)
        return NULL;

    status = TdiBuildConnectionInfo(&ConnectionInformation, TargetAddress);
    ExFreePoolWithTag(TargetAddress, TAG_NETIO);

    if (!NT_SUCCESS(status))
    {
        if (ConnectionInformation != NULL)
        {
            ExFreePoolWithTag(ConnectionInformation, TAG_AFD_TDI_CONNECTION_INFORMATION);
        }
        return NULL;
    }
    ConnectionInformation->OptionsLength = 0;
    return ConnectionInformation;
}

static NTSTATUS WSKAPI
WskBind(_In_ PWSK_SOCKET SocketParam, _In_ PSOCKADDR LocalAddress, _Reserved_ ULONG Flags, _Inout_ PIRP Irp)
{
    NTSTATUS status;
    PWSK_SOCKET_INTERNAL Socket = CONTAINING_RECORD(SocketParam, WSK_SOCKET_INTERNAL, Socket);
    BOOLEAN Udp = Socket->type == SOCK_DGRAM, Locked = FALSE;
    PTRANSPORT_ADDRESS ta;

    FUNCTION_TRACE;
    IoSetNextIrpStackLocation(Irp);

    if (Udp)
    {
        if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        {
            status = STATUS_INVALID_DEVICE_STATE;
            goto err_out;
        }
        KeWaitForSingleObject(&Socket->UdpBindLock, Executive, KernelMode, FALSE, NULL);
        Locked = TRUE;
    }
    ta = TdiTransportAddressFromSocketAddress(LocalAddress);
    if (ta == NULL)
    {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto err_out;
    }
    if (Socket->LocalAddressHandle != NULL)
    {
        ExFreePoolWithTag(ta, TAG_NETIO);
        status = STATUS_INVALID_PARAMETER;
        goto err_out;
    }

    status = TdiOpenAddressFile(&Socket->TdiName,
                                ta, AFD_SHARE_REUSE, &Socket->LocalAddressHandle, &Socket->LocalAddressFile);

    ExFreePoolWithTag(ta, TAG_NETIO);
    if (NT_SUCCESS(status))
    {
        memcpy(&Socket->LocalAddress, LocalAddress, sizeof(Socket->LocalAddress));
        if (Udp && Socket->RecvPktInfo)
            status = TdiSetInformationEx(Socket->LocalAddressFile, CL_TL_ENTITY, 0, INFO_CLASS_PROTOCOL,
                                         INFO_TYPE_ADDRESS_OBJECT, AO_OPTION_IP_PKTINFO,
                                         &Socket->RecvPktInfo, sizeof(Socket->RecvPktInfo));
        if (NT_SUCCESS(status) && Socket->ReceiveFromEvent)
            status = StartUdpReceiver(Socket);
        if (!NT_SUCCESS(status))
        {
            ObDereferenceObject(Socket->LocalAddressFile);
            ZwClose(Socket->LocalAddressHandle);
            Socket->LocalAddressFile = NULL;
            Socket->LocalAddressHandle = NULL;
        }
        if (Socket->StaticEventMask & WSK_EVENT_ACCEPT)
            QueueListening(Socket);
    }

err_out:
    if (Locked)
        KeReleaseMutex(&Socket->UdpBindLock, FALSE);
    Irp->IoStatus.Status = status;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);

    return STATUS_PENDING;
}

enum direction
{
    DIR_SEND,
    DIR_RECEIVE
};

typedef struct _UDP_SEND
{
    PWSK_SOCKET_INTERNAL Socket;
    PIRP Irp;
    WORK_QUEUE_ITEM Work;
    WSK_BUF_LIST Buffers;
    TA_IP_ADDRESS Remote;
    ULONG ControlLength;
    WSACMSGHDR Control[ANYSIZE_ARRAY];
} UDP_SEND;

static NTSTATUS
CopyUdpPayload(_In_ const WSK_BUF *Buffer, _Out_writes_bytes_(Buffer->Length) UCHAR *Data)
{
    SIZE_T Remaining = Buffer->Length;
    ULONG Offset = Buffer->Offset;

    for (PMDL Current = Buffer->Mdl; Current && Remaining; Current = Current->Next)
    {
        ULONG Available = MmGetMdlByteCount(Current);
        SIZE_T Count;
        const UCHAR *Address;

        if (Offset >= Available)
        {
            Offset -= Available;
            continue;
        }
        Count = min(Remaining, Available - Offset);
        Address = MmGetSystemAddressForMdlSafe(Current, NormalPagePriority | MdlMappingNoExecute);
        if (!Address)
            return STATUS_INSUFFICIENT_RESOURCES;
        RtlCopyMemory(Data, Address + Offset, Count);
        Data += Count;
        Remaining -= Count;
        Offset = 0;
    }
    return Remaining ? STATUS_INVALID_BUFFER_SIZE : STATUS_SUCCESS;
}

static NTSTATUS
SendUdpDatagram(_In_ const UDP_SEND *Send, _In_ const WSK_BUF *Buffer, _In_ PFILE_OBJECT AddressFile,
                _In_ PDEVICE_OBJECT Device, _Inout_ PIRP Irp, _Out_ PULONG_PTR Sent)
{
    UCHAR *Data = NULL;
    PMDL Mdl = NULL;
    KEVENT Done;
    PVOID Events[] = { &Send->Socket->StopUdpReceive, &Done };
    TDI_CONNECTION_INFORMATION Target = {0};
    NTSTATUS Status = STATUS_INSUFFICIENT_RESOURCES;

    *Sent = 0;
    if (Buffer->Length > UDP_IPV4_PAYLOAD_MAX)
        return STATUS_INVALID_BUFFER_SIZE;
    if (Buffer->Length)
    {
        Data = ExAllocatePoolUninitialized(NonPagedPoolNx, Buffer->Length, TAG_NETIO);
        if (!Data)
            return Status;
        Status = CopyUdpPayload(Buffer, Data);
        if (!NT_SUCCESS(Status))
            goto Exit;
        Mdl = IoAllocateMdl(Data, (ULONG)Buffer->Length, FALSE, FALSE, NULL);
        if (!Mdl)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto Exit;
        }
        MmBuildMdlForNonPagedPool(Mdl);
    }

    Target.RemoteAddress = (PVOID)&Send->Remote;
    Target.RemoteAddressLength = sizeof(Send->Remote);
    Target.Options = Send->ControlLength ? (PVOID)Send->Control : NULL;
    Target.OptionsLength = Send->ControlLength;
    KeInitializeEvent(&Done, NotificationEvent, FALSE);
    IoReuseIrp(Irp, STATUS_PENDING);
    Irp->Tail.Overlay.Thread = PsGetCurrentThread();
    TdiBuildSendDatagram(Irp, Device, AddressFile, CompletionFireEvent, &Done, Mdl, (ULONG)Buffer->Length, &Target);
    IoCallDriver(Device, Irp);
    Status = KeWaitForMultipleObjects(RTL_NUMBER_OF(Events), Events, WaitAny, Executive,
                                      KernelMode, FALSE, NULL, NULL);
    if (Status == STATUS_WAIT_0)
    {
        if (!KeReadStateEvent(&Done))
            IoCancelIrp(Irp);
        KeWaitForSingleObject(&Done, Executive, KernelMode, FALSE, NULL);
    }
    else
        NT_ASSERT(Status == STATUS_WAIT_1);
    Status = Irp->IoStatus.Status;
    if (NT_SUCCESS(Status))
        *Sent = Irp->IoStatus.Information;

Exit:
    if (Mdl)
        IoFreeMdl(Mdl);
    if (Data)
        ExFreePoolWithTag(Data, TAG_NETIO);
    return Status;
}

static VOID NTAPI
UdpSendWorker(_In_ PVOID Context)
{
    UDP_SEND *Send = Context;
    PWSK_SOCKET_INTERNAL Socket = Send->Socket;
    PFILE_OBJECT AddressFile;
    PDEVICE_OBJECT Device;
    PIRP TransportIrp;
    ULONG_PTR Total = 0;
    NTSTATUS Status = STATUS_INVALID_DEVICE_STATE;

    KeWaitForSingleObject(&Socket->UdpBindLock, Executive, KernelMode, FALSE, NULL);
    AddressFile = Socket->LocalAddressFile;
    KeReleaseMutex(&Socket->UdpBindLock, FALSE);
    if (!AddressFile)
        goto Exit;
    Device = IoGetRelatedDeviceObject(AddressFile);
    TransportIrp = IoAllocateIrp(Device->StackSize, FALSE);
    if (!TransportIrp)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Exit;
    }
    for (const WSK_BUF_LIST *Item = &Send->Buffers; Item; Item = Item->Next)
    {
        ULONG_PTR Sent;

        if (KeReadStateEvent(&Socket->StopUdpReceive) || Send->Irp->Cancel)
        {
            Status = STATUS_CANCELLED;
            break;
        }
        Status = SendUdpDatagram(Send, &Item->Buffer, AddressFile, Device, TransportIrp, &Sent);
        if (!NT_SUCCESS(Status))
            break;
        if (Sent > MAXULONG_PTR - Total)
        {
            Status = STATUS_INTEGER_OVERFLOW;
            break;
        }
        Total += Sent;
    }
    IoFreeIrp(TransportIrp);

Exit:
    Send->Irp->IoStatus.Status = Status;
    Send->Irp->IoStatus.Information = Total;
    IoCompleteRequest(Send->Irp, IO_NETWORK_INCREMENT);
    ExFreePoolWithTag(Send, TAG_NETIO);
    ExReleaseRundownProtection(&Socket->UdpSends);
}

static NTSTATUS
QueueUdpSend(_In_ PWSK_SOCKET_INTERNAL Socket, _In_ const WSK_BUF_LIST *Buffers, ULONG Flags,
             _In_opt_ const SOCKADDR *RemoteAddress, ULONG ControlLength, _In_opt_ const WSACMSGHDR *Control,
             _Inout_ PIRP Irp)
{
    const SOCKADDR_IN *Address = (const SOCKADDR_IN *)RemoteAddress;
    UDP_SEND *Send;
    NTSTATUS Status = STATUS_INVALID_PARAMETER;

    IoSetNextIrpStackLocation(Irp);
    if (Flags || !Buffers || !Address || Address->sin_family != AF_INET ||
        ControlLength > MAXUSHORT || (ControlLength && !Control))
        goto Exit;

    Send = ExAllocatePoolZero(NonPagedPoolNx, FIELD_OFFSET(UDP_SEND, Control) + ControlLength, TAG_NETIO);
    if (!Send)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Exit;
    }
    if (!ExAcquireRundownProtection(&Socket->UdpSends))
    {
        ExFreePoolWithTag(Send, TAG_NETIO);
        Status = STATUS_FILE_FORCED_CLOSED;
        goto Exit;
    }
    Send->Socket = Socket;
    Send->Irp = Irp;
    Send->Buffers = *Buffers;
    Send->Remote.TAAddressCount = 1;
    Send->Remote.Address[0].AddressType = TDI_ADDRESS_TYPE_IP;
    Send->Remote.Address[0].AddressLength = sizeof(TDI_ADDRESS_IP);
    Send->Remote.Address[0].Address[0].sin_port = Address->sin_port;
    Send->Remote.Address[0].Address[0].in_addr = Address->sin_addr.s_addr;
    Send->ControlLength = ControlLength;
    if (ControlLength)
        RtlCopyMemory(Send->Control, Control, ControlLength);
    IoMarkIrpPending(Irp);
    ExInitializeWorkItem(&Send->Work, UdpSendWorker, Send);
    ExQueueWorkItem(&Send->Work, DelayedWorkQueue);
    return STATUS_PENDING;

Exit:
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
    return Status;
}

static NTSTATUS WSKAPI
WskSendTo(PWSK_SOCKET SocketParam, PWSK_BUF Buffer, ULONG Flags, PSOCKADDR RemoteAddress,
          ULONG ControlLength, PCMSGHDR Control, PIRP Irp)
{
    PWSK_SOCKET_INTERNAL Socket = CONTAINING_RECORD(SocketParam, WSK_SOCKET_INTERNAL, Socket);
    WSK_BUF_LIST List = { NULL, *Buffer };

    return QueueUdpSend(Socket, &List, Flags, RemoteAddress, ControlLength, Control, Irp);
}

static NTSTATUS WSKAPI
WskSendMessages(PWSK_SOCKET SocketParam, PWSK_BUF_LIST Buffers, ULONG Flags, PSOCKADDR RemoteAddress,
                ULONG ControlLength, PCMSGHDR Control, PIRP Irp)
{
    PWSK_SOCKET_INTERNAL Socket = CONTAINING_RECORD(SocketParam, WSK_SOCKET_INTERNAL, Socket);

    return QueueUdpSend(Socket, Buffers, Flags, RemoteAddress, ControlLength, Control, Irp);
}

static NTSTATUS WSKAPI
WskReceiveFrom(
    _In_ PWSK_SOCKET SocketParam,
    _In_ PWSK_BUF Buffer,
    _Reserved_ ULONG Flags,
    _Out_opt_ PSOCKADDR RemoteAddress,
    _Inout_ PULONG ControlLength,
    _Out_writes_bytes_opt_(*ControlLength) PCMSGHDR ControlInfo,
    _Out_opt_ PULONG ControlFlags, _Inout_ PIRP Irp)
{
    FUNCTION_TRACE;

    UNIMPLEMENTED;
    if (Irp != NULL)
    {
        Irp->IoStatus.Status = STATUS_NOT_IMPLEMENTED;
        IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
    }
    return STATUS_NOT_IMPLEMENTED;
}

static NTSTATUS WSKAPI
WskReleaseUdp(_In_ PWSK_SOCKET SocketParam, _In_ PWSK_DATAGRAM_INDICATION DatagramIndication)
{
    PWSK_SOCKET_INTERNAL Socket = CONTAINING_RECORD(SocketParam, WSK_SOCKET_INTERNAL, Socket);

    if (!DatagramIndication)
        return STATUS_INVALID_PARAMETER;
    do
    {
        UDP_INDICATION *Indication = RemoveUdpIndication(Socket, DatagramIndication);

        if (!Indication)
            return STATUS_INVALID_PARAMETER;
        DatagramIndication = Indication->Public.Next;
        DereferenceUdpIndication(Indication);
    } while (DatagramIndication);
    return STATUS_SUCCESS;
}

static NTSTATUS WSKAPI
WskReleaseTcp(_In_ PWSK_SOCKET SocketParam, _In_ PWSK_DATA_INDICATION DataIndication)
{
    FUNCTION_TRACE;

    UNIMPLEMENTED;

    return STATUS_NOT_IMPLEMENTED;
}

static NTSTATUS WSKAPI
WskGetLocalAddress(_In_ PWSK_SOCKET SocketParam, _Out_ PSOCKADDR LocalAddress, _Inout_ PIRP Irp)
{
    PWSK_SOCKET_INTERNAL Socket = CONTAINING_RECORD(SocketParam, WSK_SOCKET_INTERNAL, Socket);
    NTSTATUS Status = STATUS_INVALID_DEVICE_STATE;
    BOOLEAN Udp = Socket->type == SOCK_DGRAM;

    if (KeGetCurrentIrql() == PASSIVE_LEVEL)
    {
        if (Udp)
            KeWaitForSingleObject(&Socket->UdpBindLock, Executive, KernelMode, FALSE, NULL);
        if (Socket->LocalAddressFile)
            Status = QueryLocalAddress(Socket->LocalAddressFile, (PSOCKADDR_IN)LocalAddress);
        else if (Socket->ConnectionFile)
            Status = QueryLocalAddress(Socket->ConnectionFile, (PSOCKADDR_IN)LocalAddress);
        if (Udp)
            KeReleaseMutex(&Socket->UdpBindLock, FALSE);
    }
    IoSetNextIrpStackLocation(Irp);
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
    return Status;
}

static NTSTATUS WSKAPI
WskGetRemoteAddress(_In_ PWSK_SOCKET SocketParam, _Out_ PSOCKADDR RemoteAddress, _Inout_ PIRP Irp)
{
    FUNCTION_TRACE;

    PWSK_SOCKET_INTERNAL Socket = CONTAINING_RECORD(SocketParam, WSK_SOCKET_INTERNAL, Socket);
    NTSTATUS Status = STATUS_INVALID_PARAMETER;

    IoSetNextIrpStackLocation(Irp);
    if (Socket != NULL)
    {
        memcpy(RemoteAddress, &Socket->RemoteAddress, sizeof(*RemoteAddress));
        Status = STATUS_SUCCESS;
    }
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);

    return STATUS_PENDING;  /* Caller has to wait for his completion routine */
}

static NTSTATUS WSKAPI
WskSocketConnect(
    _In_ PWSK_CLIENT Client,
    _In_ USHORT SocketType,
    _In_ ULONG Protocol,
    _In_ PSOCKADDR LocalAddress,
    _In_ PSOCKADDR RemoteAddress,
    _In_ ULONG Flags,
    _In_opt_ PVOID SocketContext,
    _In_opt_ const WSK_CLIENT_CONNECTION_DISPATCH * Dispatch,
    _In_opt_ PEPROCESS OwningProcess,
    _In_opt_ PETHREAD OwningThread,
    _In_opt_ PSECURITY_DESCRIPTOR SecurityDescriptor,
    _Inout_ PIRP Irp)
{
    FUNCTION_TRACE;

    UNIMPLEMENTED;
    if (Irp != NULL)
    {
        Irp->IoStatus.Status = STATUS_NOT_IMPLEMENTED;
        IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
    }
    return STATUS_NOT_IMPLEMENTED;
}

static NTSTATUS WSKAPI
WskControlClient(
    _In_ PWSK_CLIENT Client,
    _In_ ULONG ControlCode,
    _In_ SIZE_T InputSize,
    _In_reads_bytes_opt_(InputSize) PVOID InputBuffer,
    _In_ SIZE_T OutputSize,
    _Out_writes_bytes_opt_(OutputSize) PVOID OutputBuffer,
    _Out_opt_ SIZE_T * OutputSizeReturned, _Inout_opt_ PIRP Irp)
{
    PNETIO_WSK_CLIENT State = Client;
    NTSTATUS Status;

    NT_ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);
    if (Irp)
    {
        Status = (ControlCode == WSK_TRANSPORT_LIST_QUERY || ControlCode == WSK_SET_STATIC_EVENT_CALLBACKS ||
                  ControlCode == WSK_TDI_BEHAVIOR) ? STATUS_INVALID_PARAMETER : STATUS_NOT_IMPLEMENTED;
        Irp->IoStatus.Status = Status;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
        return Status;
    }

    if (!State)
        return STATUS_INVALID_PARAMETER;

    switch (ControlCode)
    {
        case WSK_TRANSPORT_LIST_QUERY:
        {
            WSK_TRANSPORT Transports[2] = {0};

            if (InputSize || InputBuffer || !OutputSizeReturned || (OutputSize && !OutputBuffer))
                return STATUS_INVALID_PARAMETER;
            *OutputSizeReturned = sizeof(Transports);
            if (OutputSize < sizeof(Transports))
                return STATUS_BUFFER_OVERFLOW;

            Transports[0].Version = Transports[1].Version = 2;
            Transports[0].AddressFamily = Transports[1].AddressFamily = AF_INET;
            Transports[0].SocketType = SOCK_STREAM;
            Transports[0].Protocol = IPPROTO_TCP;
            Transports[0].ProviderId = NPI_MS_TCP_MODULEID.Guid;
            Transports[1].SocketType = SOCK_DGRAM;
            Transports[1].Protocol = IPPROTO_UDP;
            Transports[1].ProviderId = NPI_MS_UDP_MODULEID.Guid;
            RtlCopyMemory(OutputBuffer, Transports, sizeof(Transports));
            return STATUS_SUCCESS;
        }

        case WSK_SET_STATIC_EVENT_CALLBACKS:
        case WSK_TDI_BEHAVIOR:
        {
            ULONG Mask = 0;
            KIRQL OldIrql;

            if (OutputSize || OutputBuffer || OutputSizeReturned || !InputBuffer)
                return STATUS_INVALID_PARAMETER;
            if (ControlCode == WSK_SET_STATIC_EVENT_CALLBACKS)
            {
                const WSK_EVENT_CALLBACK_CONTROL *Control = InputBuffer;

                if (InputSize != sizeof(*Control) || !Control->NpiId ||
                    !IsEqualGUID(Control->NpiId, &NPI_WSK_INTERFACE_ID) ||
                    (Control->EventMask & WSK_EVENT_DISABLE))
                {
                    return STATUS_INVALID_PARAMETER;
                }
                Mask = Control->EventMask;
                if (Mask & ~(WSK_EVENT_ACCEPT | WSK_EVENT_RECEIVE_FROM))
                    return STATUS_NOT_SUPPORTED;
            }
            else if (InputSize != sizeof(ULONG) || (*(const ULONG *)InputBuffer & ~WSK_TDI_BEHAVIOR_BYPASS_TDI))
            {
                return STATUS_INVALID_PARAMETER;
            }

            KeAcquireSpinLock(&State->ControlLock, &OldIrql);
            Status = STATUS_INVALID_DEVICE_STATE;
            if (!State->SocketCreated)
            {
                State->StaticEventMask |= Mask;
                Status = STATUS_SUCCESS;
            }
            KeReleaseSpinLock(&State->ControlLock, OldIrql);
            return Status;
        }

        default:
            return STATUS_NOT_IMPLEMENTED;
    }
}

static WSK_PROVIDER_DATAGRAM_DISPATCH UdpDispatch = {
    .WskControlSocket = WskControlSocket,
    .WskCloseSocket = WskCloseSocket,
    .WskBind = WskBind,
    .WskSendTo = WskSendTo,
    .WskReceiveFrom = WskReceiveFrom,
    .WskRelease = WskReleaseUdp,
    .WskGetLocalAddress = WskGetLocalAddress,
    .WskSendMessages = WskSendMessages,
};

/* Connection oriented routines (TCP/IP) */

static NTSTATUS WSKAPI
WskConnect(_In_ PWSK_SOCKET SocketParam, _In_ PSOCKADDR RemoteAddress, _Reserved_ ULONG Flags, _Inout_ PIRP Irp)
{
    PTDI_CONNECTION_INFORMATION TargetConnectionInfo, PeerAddrRet;
    PIRP tdiIrp;
    PWSK_SOCKET_INTERNAL Socket = CONTAINING_RECORD(SocketParam, WSK_SOCKET_INTERNAL, Socket);
    NTSTATUS status, status2;
    PNETIO_CONTEXT NetioContext;

    FUNCTION_TRACE;

    IoSetNextIrpStackLocation(Irp);

    status = STATUS_INVALID_PARAMETER;
    if (Socket->LocalAddressHandle == NULL)
    {
        DPRINT1("LocalAddressHandle is not set, need to bind your socket before connecting\n");
        goto err_out;
    }

    status = STATUS_INSUFFICIENT_RESOURCES;
    NetioContext = ExAllocatePoolUninitialized(NonPagedPool, sizeof(*NetioContext), TAG_NETIO);
    if (NetioContext == NULL)
    {
        goto err_out;
    }
    NetioContext->socket = Socket;
    NetioContext->UserIrp = Irp;

    tdiIrp = NULL;

    status = TdiAssociateAddressFile(Socket->LocalAddressHandle, Socket->ConnectionFile);
    if (!NT_SUCCESS(status))
    {
        goto err_out_free_nc;
    }
    Socket->ConnectionFileAssociated = TRUE;

    TargetConnectionInfo = TdiConnectionInfoFromSocketAddress(RemoteAddress);
    if (TargetConnectionInfo == NULL)
    {
        goto err_out_free_nc_and_disassociate;
    }
    NetioContext->TargetConnectionInfo = TargetConnectionInfo;

    PeerAddrRet = NULL;
    TdiBuildNullConnectionInfo(&PeerAddrRet, TDI_ADDRESS_TYPE_IP);
    if (PeerAddrRet == NULL)
    {
        goto err_out_free_nc_and_tci;
    }
    PeerAddrRet->OptionsLength = 0;
    NetioContext->PeerAddrRet = PeerAddrRet;

    IoMarkIrpPending(Irp);
    ReferenceSocket(Socket);

    status = TdiConnect(&tdiIrp, Socket->ConnectionFile, TargetConnectionInfo, PeerAddrRet, NetioComplete, NetioContext);

    if (!NT_SUCCESS(status))
    {
        /* If allocating tdiIrp fails we get here.
         * Call the IoCompletion of the application's Irp so this Irp
         * gets freed.
         */
        ExFreePoolWithTag(PeerAddrRet, TAG_NETIO);
        DereferenceSocket(Socket);
        goto err_out_free_nc_and_tci;
    }
    return STATUS_PENDING;

err_out_free_nc_and_tci:
    ExFreePoolWithTag(TargetConnectionInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);

err_out_free_nc_and_disassociate:
    status2 = TdiDisassociateAddressFile(Socket->ConnectionFile);
    if (!NT_SUCCESS(status2))
    {
        DPRINT1("Warning: TdiDisassociateAddressFile returned status %08x\n", status);
    }
    Socket->ConnectionFileAssociated = FALSE;

err_out_free_nc:
    ExFreePoolWithTag(NetioContext, TAG_NETIO);

err_out:
    Irp->IoStatus.Status = status;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);

    return status;
}

static NTSTATUS WSKAPI
WskStreamIo(
    _In_ PWSK_SOCKET SocketParam,
    _In_ PWSK_BUF Buffer,
    _In_ ULONG Flags,
     _Inout_ PIRP Irp,
    _In_ enum direction Direction)
{
    PIRP tdiIrp = NULL;
    PWSK_SOCKET_INTERNAL Socket = CONTAINING_RECORD(SocketParam, WSK_SOCKET_INTERNAL, Socket);
    NTSTATUS status;
    void *BufferData;
    PNETIO_CONTEXT NetioContext;

    FUNCTION_TRACE;

    IoSetNextIrpStackLocation(Irp);
    status = STATUS_INSUFFICIENT_RESOURCES;

    NetioContext = ExAllocatePoolUninitialized(NonPagedPool, sizeof(*NetioContext), TAG_NETIO);
    if (NetioContext == NULL)
    {
        goto err_out;
    }
    NetioContext->socket = Socket;
    NetioContext->UserIrp = Irp;

    NetioContext->TargetConnectionInfo = NULL;
    NetioContext->PeerAddrRet = NULL;

    BufferData = MmGetSystemAddressForMdlSafe(Buffer->Mdl, NormalPagePriority);
    if (BufferData == NULL)
    {
        DPRINT1("Error mapping MDL\n");
        goto err_out_free_nc;
    }

    IoMarkIrpPending(Irp);
    ReferenceSocket(Socket);

    if (Direction == DIR_SEND)
    {
        /* This will create a tdiIrp */
        status = TdiSend(&tdiIrp, Socket->ConnectionFile, 0, ((char *)BufferData) + Buffer->Offset,
                    Buffer->Length, NetioComplete, NetioContext);
    }
    else
    {
        status = TdiReceive(&tdiIrp, Socket->ConnectionFile, 0, ((char *)BufferData) + Buffer->Offset,
                       Buffer->Length, NetioComplete, NetioContext);
    }

    /* If allocating tdiIrp fails we get here.
     * Call the IoCompletion of the application's Irp so this Irp
     * gets freed.
     */
    if (!NT_SUCCESS(status))
    {
        goto err_out_free_nc;	/* caller has to clean up mdl mapping */
    }
    return STATUS_PENDING;

err_out_free_nc:
    ExFreePoolWithTag(NetioContext, TAG_NETIO);

err_out:
    Irp->IoStatus.Status = status;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);

    return status;
}

static NTSTATUS WSKAPI
WskSend(_In_ PWSK_SOCKET SocketParam, _In_ PWSK_BUF Buffer, _In_ ULONG Flags, _Inout_ PIRP Irp)
{
    FUNCTION_TRACE;

    return WskStreamIo(SocketParam, Buffer, Flags, Irp, DIR_SEND);
}

static NTSTATUS WSKAPI
WskReceive(_In_ PWSK_SOCKET SocketParam, _In_ PWSK_BUF Buffer, _In_ ULONG Flags, _Inout_ PIRP Irp)
{
    FUNCTION_TRACE;

    return WskStreamIo(SocketParam, Buffer, Flags, Irp, DIR_RECEIVE);
}

static NTSTATUS WSKAPI
WskDisconnect(_In_ PWSK_SOCKET SocketParam, _In_opt_ PWSK_BUF Buffer, _In_ ULONG Flags, _Inout_ PIRP Irp)
{
    PWSK_SOCKET_INTERNAL Socket = CONTAINING_RECORD(SocketParam, WSK_SOCKET_INTERNAL, Socket);
    PNETIO_CONTEXT NetioContext;
    PIRP TdiIrp = NULL;
    NTSTATUS Status;

    FUNCTION_TRACE;

    IoSetNextIrpStackLocation(Irp);
    if (Buffer || (Flags & ~WSK_FLAG_ABORTIVE))
    {
        Status = STATUS_INVALID_PARAMETER;
        goto err_out;
    }
    if (!Socket->ConnectionFile)
    {
        Status = STATUS_FILE_FORCED_CLOSED;
        goto err_out;
    }

    NetioContext = ExAllocatePoolZero(NonPagedPool, sizeof(*NetioContext), TAG_NETIO);
    if (!NetioContext)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto err_out;
    }
    NetioContext->socket = Socket;
    NetioContext->UserIrp = Irp;

    IoMarkIrpPending(Irp);
    ReferenceSocket(Socket);
    Status = TdiDisconnect(&TdiIrp, Socket->ConnectionFile, NULL,
                           (Flags & WSK_FLAG_ABORTIVE) ? TDI_DISCONNECT_ABORT : TDI_DISCONNECT_RELEASE,
                           NetioComplete, NetioContext, NULL, NULL);
    if (!NT_SUCCESS(Status))
    {
        DereferenceSocket(Socket);
        ExFreePoolWithTag(NetioContext, TAG_NETIO);
        goto err_out;
    }
    return STATUS_PENDING;

err_out:
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
    return Status;
}


static WSK_PROVIDER_CONNECTION_DISPATCH TcpDispatch = {
    .WskControlSocket = WskControlSocket,
    .WskCloseSocket = WskCloseSocket,
    .WskBind = WskBind,
    .WskConnect = WskConnect,
    .WskGetLocalAddress = WskGetLocalAddress,
    .WskGetRemoteAddress = WskGetRemoteAddress,
    .WskSend = WskSend,
    .WskReceive = WskReceive,
    .WskDisconnect = WskDisconnect,
    .WskRelease = WskReleaseTcp,
    /* TODO: WskConnectEx, WskSendEx and WskReceiveEx are not implemented; the entries stay NULL */
};

static NTSTATUS WSKAPI
WskSocket(
    _In_ PWSK_CLIENT Client,
    _In_ ADDRESS_FAMILY AddressFamily,
    _In_ USHORT SocketType,
    _In_ ULONG Protocol,
    _In_ ULONG Flags,
    _In_opt_ PVOID SocketContext,
    _In_opt_ const VOID * Dispatch,
    _In_opt_ PEPROCESS OwningProcess,
    _In_opt_ PETHREAD OwningThread,
    _In_opt_ PSECURITY_DESCRIPTOR SecurityDescriptor,
    _Inout_ PIRP Irp)
{
    PWSK_SOCKET_INTERNAL Socket;
    PNETIO_WSK_CLIENT State = Client;
    NTSTATUS status;

    FUNCTION_TRACE;

    IoSetNextIrpStackLocation(Irp);

    if (AddressFamily != AF_INET)
    {
        DPRINT1("Address family %d not supported\n", AddressFamily);
        status = STATUS_NOT_SUPPORTED;
        goto err_out;
    }
    switch (SocketType)
    {
        case SOCK_DGRAM:
            if (Protocol != IPPROTO_UDP)
            {
                DPRINT1("SOCK_DGRAM only supports IPPROTO_UDP\n");
                status = STATUS_INVALID_PARAMETER;
                goto err_out;
            }
            if (Flags != WSK_FLAG_DATAGRAM_SOCKET)
            {
                DPRINT1("SOCK_DGRAM flags must be WSK_FLAG_DATAGRAM_SOCKET\n");
                status = STATUS_INVALID_PARAMETER;
                goto err_out;
            }
            break;

        case SOCK_STREAM:
            if (Protocol != IPPROTO_TCP)
            {
                DPRINT1("SOCK_STREAM only supports IPPROTO_TCP\n");
                status = STATUS_INVALID_PARAMETER;
                goto err_out;
            }
            if ((Flags != WSK_FLAG_CONNECTION_SOCKET) && (Flags != WSK_FLAG_LISTEN_SOCKET))
            {
                DPRINT1("SOCK_STREAM flags must be either WSK_FLAG_CONNECTION_SOCKET or WSK_FLAG_LISTEN_SOCKET\n");
                status = STATUS_INVALID_PARAMETER;
                goto err_out;
            }
            break;

        case SOCK_RAW:
            DPRINT1("SOCK_RAW not supported\n");
            status = STATUS_NOT_SUPPORTED;
            goto err_out;

        default:
            status = STATUS_INVALID_PARAMETER;
            goto err_out;
    }

    Socket = ExAllocatePoolZero(NonPagedPool, sizeof(*Socket), TAG_NETIO);
    if (Socket == NULL)
    {
        DPRINT1("WskSocket: Out of memory\n");
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto err_out;
    }
    Socket->family = AddressFamily;
    Socket->type = SocketType;
    Socket->proto = Protocol;
    Socket->WskFlags = Flags;
    Socket->user_context = SocketContext;
    Socket->ListenDispatch = Dispatch;
    Socket->RefCount = 1;            /* DereferenceSocket() is in WskCloseSocket */

    switch (SocketType)
    {
        case SOCK_DGRAM:
            Socket->Socket.Dispatch = &UdpDispatch;
            RtlInitUnicodeString(&Socket->TdiName, L"\\Device\\Udp");
            KeInitializeMutex(&Socket->UdpBindLock, 0);
            KeInitializeEvent(&Socket->StopUdpReceive, NotificationEvent, FALSE);
            ExInitializeRundownProtection(&Socket->UdpSends);
            KeInitializeSpinLock(&Socket->UdpIndicationsLock);
            InitializeListHead(&Socket->UdpIndications);
            break;
        case SOCK_STREAM:
            Socket->Socket.Dispatch = &TcpDispatch;
            RtlInitUnicodeString(&Socket->TdiName, L"\\Device\\Tcp");

            if (Flags != WSK_FLAG_LISTEN_SOCKET)
            {
                status = TdiOpenConnectionEndpointFile(&Socket->TdiName, &Socket->ConnectionHandle, &Socket->ConnectionFile);
                if (!NT_SUCCESS(status))
                {
                    DPRINT1("Could not open TDI handle, status is %x\n", status);
                    ExFreePoolWithTag(Socket, TAG_NETIO);
                    goto err_out;
                }
            }
            else
            {
                KeInitializeEvent(&Socket->StartListenEvent, SynchronizationEvent, FALSE);
                Socket->ListenThreadShouldRun = TRUE;

                status = PsCreateSystemThread(&Socket->ListenThreadHandle, THREAD_ALL_ACCESS, NULL, NULL, NULL, RequeueListenThread, Socket);
                if (!NT_SUCCESS(status))
                {
                    DPRINT1("Could not start listen thread, status is %x\n", status);
                    ExFreePoolWithTag(Socket, TAG_NETIO);
                    goto err_out;
                }
                status = ObReferenceObjectByHandle(Socket->ListenThreadHandle, THREAD_ALL_ACCESS, NULL, KernelMode, (void **)&Socket->ListenThread, NULL);
                if (!NT_SUCCESS(status))
                {
                    DPRINT1("Could not get a PKTHREAD object, status is %x\n", status);
                    ExFreePoolWithTag(Socket, TAG_NETIO);
                    goto err_out;
                }
                ZwClose(Socket->ListenThreadHandle);
            }

            if (Flags == WSK_FLAG_LISTEN_SOCKET && Socket->ListenDispatch == NULL)
            {
                DPRINT1("Warning: no callbacks given for listen socket\n");
            }
            break;

        default:
            DPRINT1("Socket type not yet supported\n");
            status = STATUS_NOT_SUPPORTED;
            goto err_out;
    }

    if (State)
    {
        KIRQL OldIrql;

        if (!ExAcquireRundownProtection(&State->References))
        {
            DereferenceSocket(Socket);
            status = STATUS_DEVICE_NOT_READY;
            goto err_out;
        }
        Socket->Client = State;
        KeAcquireSpinLock(&State->ControlLock, &OldIrql);
        if (Flags == WSK_FLAG_DATAGRAM_SOCKET &&
            (State->StaticEventMask & WSK_EVENT_RECEIVE_FROM) && Dispatch)
            Socket->ReceiveFromEvent = ((const WSK_CLIENT_DATAGRAM_DISPATCH *)Dispatch)->WskReceiveFromEvent;
        State->SocketCreated = TRUE;
        if (Flags == WSK_FLAG_LISTEN_SOCKET && Socket->ListenDispatch && Socket->ListenDispatch->WskAcceptEvent)
            Socket->StaticEventMask = State->StaticEventMask & WSK_EVENT_ACCEPT;
        Socket->CallbackMask = Socket->StaticEventMask;
        KeReleaseSpinLock(&State->ControlLock, OldIrql);
    }

    Irp->IoStatus.Information = (ULONG_PTR)Socket;
    status = STATUS_SUCCESS;

err_out:
    Irp->IoStatus.Status = status;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);

    return STATUS_PENDING;
}

static WSK_PROVIDER_DISPATCH provider_dispatch = {
    .Version = MAKE_WSK_VERSION(1, 0),
    .Reserved = 0,
    .WskSocket = WskSocket,
    .WskSocketConnect = WskSocketConnect,
    .WskControlClient = WskControlClient,
    .WskGetAddressInfo = WskGetAddressInfo,
    .WskFreeAddressInfo = WskFreeAddressInfo,
    .WskGetNameInfo = WskGetNameInfo
};

NTSTATUS WSKAPI
WskRegister(_In_ PWSK_CLIENT_NPI client_npi, _Out_ PWSK_REGISTRATION reg)
{
    PNETIO_WSK_CLIENT State;

    if (!client_npi || !client_npi->Dispatch || !reg)
        return STATUS_INVALID_PARAMETER;
    State = ExAllocatePoolZero(NonPagedPoolNx, sizeof(*State), TAG_NETIO);
    if (!State)
        return STATUS_INSUFFICIENT_RESOURCES;
    ExInitializeRundownProtection(&State->References);
    KeInitializeSpinLock(&State->ControlLock);
    reg->ReservedRegistrationState = 0;
    reg->ReservedRegistrationContext = State;
    KeInitializeSpinLock(&reg->ReservedRegistrationLock);

    return STATUS_SUCCESS;
}

NTSTATUS WSKAPI
WskCaptureProviderNPI(_In_ PWSK_REGISTRATION reg, _In_ ULONG wait, _Out_ PWSK_PROVIDER_NPI npi)
{
    PNETIO_WSK_CLIENT State;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(wait);
    if (!reg || !npi)
        return STATUS_INVALID_PARAMETER;
    KeAcquireSpinLock(&reg->ReservedRegistrationLock, &OldIrql);
    State = reg->ReservedRegistrationContext;
    if (!State || State->Deregistering || State->Captures == MAXULONG ||
        !ExAcquireRundownProtection(&State->References))
    {
        KeReleaseSpinLock(&reg->ReservedRegistrationLock, OldIrql);
        return STATUS_DEVICE_NOT_READY;
    }
    State->Captures++;
    KeReleaseSpinLock(&reg->ReservedRegistrationLock, OldIrql);
    npi->Client = State;
    npi->Dispatch = &provider_dispatch;
    return STATUS_SUCCESS;
}

VOID WSKAPI
WskReleaseProviderNPI(_In_ PWSK_REGISTRATION reg)
{
    PNETIO_WSK_CLIENT State;
    KIRQL OldIrql;

    KeAcquireSpinLock(&reg->ReservedRegistrationLock, &OldIrql);
    State = reg->ReservedRegistrationContext;
    NT_ASSERT(State && State->Captures);
    if (State && State->Captures)
    {
        State->Captures--;
        KeReleaseSpinLock(&reg->ReservedRegistrationLock, OldIrql);
        ExReleaseRundownProtection(&State->References);
        return;
    }
    KeReleaseSpinLock(&reg->ReservedRegistrationLock, OldIrql);
}

VOID WSKAPI
WskDeregister(_In_ PWSK_REGISTRATION reg)
{
    PNETIO_WSK_CLIENT State;
    KIRQL OldIrql;

    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    KeAcquireSpinLock(&reg->ReservedRegistrationLock, &OldIrql);
    State = reg->ReservedRegistrationContext;
    NT_ASSERT(State && !State->Deregistering);
    if (!State || State->Deregistering)
    {
        KeReleaseSpinLock(&reg->ReservedRegistrationLock, OldIrql);
        return;
    }
    State->Deregistering = TRUE;
    KeReleaseSpinLock(&reg->ReservedRegistrationLock, OldIrql);

    ExWaitForRundownProtectionRelease(&State->References);
    KeAcquireSpinLock(&reg->ReservedRegistrationLock, &OldIrql);
    NT_ASSERT(State->Captures == 0);
    reg->ReservedRegistrationContext = NULL;
    KeReleaseSpinLock(&reg->ReservedRegistrationLock, OldIrql);
    ExFreePoolWithTag(State, TAG_NETIO);
}

NTSTATUS
NTAPI
NetioSetTriageBlock(VOID)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
NsiEnumerateObjectsAllParametersEx(VOID)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
NsiRegisterChangeNotificationEx(VOID)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
NsiSetAllParametersEx(VOID)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
NsiSetObjectSecurity(VOID)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
NsiSetParameterEx(VOID)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}
