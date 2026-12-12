/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Verify the WSK transport list and client controls
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <kmt_test.h>
#include <ws2def.h>
#include <ws2ipdef.h>
#include <wsk.h>

typedef struct _UDP_TEST_CONTEXT
{
    KEVENT Received;
    PWSK_DATAGRAM_INDICATION Retained;
    SOCKADDR_IN Sender;
    UCHAR Value;
    BOOLEAN Retain;
    LONG Expected;
    LONG Seen;
} UDP_TEST_CONTEXT;

static NTSTATUS NTAPI
CompleteTestIrp(PDEVICE_OBJECT DeviceObject, PIRP Irp, PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent(Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS
WaitForTestIrp(PIRP Irp, PKEVENT Event, NTSTATUS Status)
{
    if (Status == STATUS_PENDING)
        KeWaitForSingleObject(Event, Executive, KernelMode, FALSE, NULL);
    if (KeReadStateEvent(Event))
        return Irp->IoStatus.Status;
    return Status;
}

static VOID
PrepareTestIrp(PIRP Irp, PKEVENT Event)
{
    IoReuseIrp(Irp, STATUS_NOT_SUPPORTED);
    KeClearEvent(Event);
    IoSetCompletionRoutine(Irp, CompleteTestIrp, Event, TRUE, TRUE, TRUE);
}

static VOID
CheckDatagram(const UDP_TEST_CONTEXT *Context, const WSK_DATAGRAM_INDICATION *Indication)
{
    const SOCKADDR_IN *Source;
    const WSACMSGHDR *Control;
    const UCHAR *Data;

    ok(Indication != NULL, "Socket reported no datagram\n");
    if (!Indication)
        return;
    ok_eq_size(Indication->Buffer.Length, 1);
    if (Indication->Buffer.Mdl && Indication->Buffer.Length == 1)
    {
        Data = MmGetSystemAddressForMdlSafe(Indication->Buffer.Mdl, NormalPagePriority);
        ok(Data != NULL, "Could not map datagram\n");
        if (Data)
            ok_eq_ulong(Data[Indication->Buffer.Offset], Context->Value);
    }

    Source = (const SOCKADDR_IN *)Indication->RemoteAddress;
    ok(Source != NULL, "Missing source address\n");
    if (Source)
    {
        ok_eq_ulong(Source->sin_family, AF_INET);
        ok_eq_ulong(Source->sin_port, Context->Sender.sin_port);
        ok_eq_ulong(Source->sin_addr.s_addr, Context->Sender.sin_addr.s_addr);
    }

    Control = Indication->ControlInfo;
    ok(Control && Indication->ControlInfoLength >= WSA_CMSG_LEN(sizeof(IN_PKTINFO)),
       "Missing IP_PKTINFO control information\n");
    if (Control && Indication->ControlInfoLength >= WSA_CMSG_LEN(sizeof(IN_PKTINFO)))
    {
        ok_eq_size(Control->cmsg_len, WSA_CMSG_LEN(sizeof(IN_PKTINFO)));
        ok_eq_int(Control->cmsg_level, IPPROTO_IP);
        ok_eq_int(Control->cmsg_type, IP_PKTINFO);
        ok_eq_ulong(((const IN_PKTINFO *)WSA_CMSG_DATA(Control))->ipi_addr.s_addr,
                    RtlUlongByteSwap(0x7f000001));
    }
}

static NTSTATUS WSKAPI
ReceiveTestDatagram(PVOID SocketContext, ULONG Flags, PWSK_DATAGRAM_INDICATION Indication)
{
    UDP_TEST_CONTEXT *Context = SocketContext;
    BOOLEAN Retain = Context->Retain && Indication != NULL;
    LONG Count = 0;

    UNREFERENCED_PARAMETER(Flags);
    ok(Indication != NULL, "Socket reported no datagram\n");
    for (PWSK_DATAGRAM_INDICATION Item = Indication; Item; Item = Item->Next)
    {
        CheckDatagram(Context, Item);
        ++Count;
    }
    if (Retain)
        Context->Retained = Indication;
    if (!Count || InterlockedExchangeAdd(&Context->Seen, Count) + Count >= Context->Expected)
        KeSetEvent(&Context->Received, IO_NO_INCREMENT, FALSE);
    return Retain ? STATUS_PENDING : STATUS_SUCCESS;
}

static VOID
TestUdpCallbacks(const WSK_PROVIDER_NPI *Provider, const WSK_PROVIDER_NPI *SenderProvider)
{
    static const WSK_CLIENT_DATAGRAM_DISPATCH ClientDispatch = { ReceiveTestDatagram };
    static UCHAR Data[2] = { 0x31, 0x42 };
    static UCHAR ExtraData = 0x42;
    UDP_TEST_CONTEXT Context = {0};
    SOCKADDR_IN Address = {0}, Destination;
    PWSK_SOCKET Receiver = NULL, Sender = NULL;
    const WSK_PROVIDER_DATAGRAM_DISPATCH *Dispatch;
    ULONG Enable = 1;
    PIRP Irp = IoAllocateIrp(1, FALSE);
    PMDL Mdl = NULL, ExtraMdl = NULL;
    KEVENT Done;
    NTSTATUS Status;

    if (skip(Irp != NULL, "Could not allocate WSK test IRP\n"))
        return;
    KeInitializeEvent(&Done, NotificationEvent, FALSE);
    KeInitializeEvent(&Context.Received, NotificationEvent, FALSE);
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = RtlUlongByteSwap(0x7f000001);
    Destination = Address;
    Context.Sender = Address;

    PrepareTestIrp(Irp, &Done);
    Status = Provider->Dispatch->WskSocket(Provider->Client, AF_INET, SOCK_DGRAM, IPPROTO_UDP,
                                           WSK_FLAG_DATAGRAM_SOCKET, &Context, &ClientDispatch, NULL, NULL, NULL, Irp);
    Status = WaitForTestIrp(Irp, &Done, Status);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Exit;
    Receiver = (PWSK_SOCKET)Irp->IoStatus.Information;
    Dispatch = Receiver->Dispatch;

    PrepareTestIrp(Irp, &Done);
    Status = Dispatch->WskControlSocket(Receiver, WskSetOption, IP_PKTINFO, IPPROTO_IP,
                                        sizeof(Enable), &Enable, 0, NULL, NULL, Irp);
    Status = WaitForTestIrp(Irp, &Done, Status);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Exit;
    PrepareTestIrp(Irp, &Done);
    Status = WaitForTestIrp(Irp, &Done, Dispatch->WskBind(Receiver, (PSOCKADDR)&Address, 0, Irp));
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Exit;
    PrepareTestIrp(Irp, &Done);
    Status = WaitForTestIrp(Irp, &Done, Dispatch->WskGetLocalAddress(Receiver, (PSOCKADDR)&Destination, Irp));
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok(Destination.sin_port != 0, "Ephemeral port was not assigned\n");
    if (!NT_SUCCESS(Status) || Destination.sin_port == 0)
        goto Exit;

    PrepareTestIrp(Irp, &Done);
    Status = SenderProvider->Dispatch->WskSocket(SenderProvider->Client, AF_INET, SOCK_DGRAM, IPPROTO_UDP,
                                                 WSK_FLAG_DATAGRAM_SOCKET, NULL, NULL, NULL, NULL, NULL, Irp);
    Status = WaitForTestIrp(Irp, &Done, Status);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Exit;
    Sender = (PWSK_SOCKET)Irp->IoStatus.Information;
    Dispatch = Sender->Dispatch;
    PrepareTestIrp(Irp, &Done);
    Status = WaitForTestIrp(Irp, &Done, Dispatch->WskBind(Sender, (PSOCKADDR)&Address, 0, Irp));
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Exit;
    PrepareTestIrp(Irp, &Done);
    Status = WaitForTestIrp(Irp, &Done, Dispatch->WskGetLocalAddress(Sender, (PSOCKADDR)&Context.Sender, Irp));
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        goto Exit;

    Mdl = IoAllocateMdl(Data, sizeof(Data), FALSE, FALSE, NULL);
    if (skip(Mdl != NULL, "Could not allocate datagram MDL\n"))
        goto Exit;
    MmBuildMdlForNonPagedPool(Mdl);
    for (ULONG Index = 0; Index < RTL_NUMBER_OF(Data); ++Index)
    {
        WSK_BUF Datagram = { Mdl, Index, 1 };

        Context.Value = Data[Index];
        Context.Retain = Index != 0;
        Context.Expected = 1;
        InterlockedExchange(&Context.Seen, 0);
        KeClearEvent(&Context.Received);
        PrepareTestIrp(Irp, &Done);
        Status = Dispatch->WskSendTo(Sender, &Datagram, 0, (PSOCKADDR)&Destination, 0, NULL, Irp);
        Status = WaitForTestIrp(Irp, &Done, Status);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
            goto Exit;
        ok_eq_size(Irp->IoStatus.Information, 1);
        KeWaitForSingleObject(&Context.Received, Executive, KernelMode, FALSE, NULL);
        ok_eq_long(Context.Seen, 1);
        if (Context.Retain)
        {
            const WSK_PROVIDER_DATAGRAM_DISPATCH *ReceiverDispatch = Receiver->Dispatch;
            ok(Context.Retained != NULL, "Receive indication was not retained\n");
            if (Context.Retained)
            {
                CheckDatagram(&Context, Context.Retained);
                ok_eq_hex(ReceiverDispatch->WskRelease(Receiver, Context.Retained), STATUS_SUCCESS);
            }
        }
    }

    ok(Dispatch->WskSendMessages != NULL, "WSK batch send is unavailable\n");
    if (!Dispatch->WskSendMessages)
        goto Exit;
    ExtraMdl = IoAllocateMdl(&ExtraData, sizeof(ExtraData), FALSE, FALSE, NULL);
    if (skip(ExtraMdl != NULL, "Could not allocate second datagram MDL\n"))
        goto Exit;
    MmBuildMdlForNonPagedPool(ExtraMdl);
    {
        WSK_BUF_LIST Second = { NULL, { ExtraMdl, 0, 1 } };
        WSK_BUF_LIST First = { &Second, { Mdl, 1, 1 } };

        Context.Retain = FALSE;
        Context.Expected = 2;
        InterlockedExchange(&Context.Seen, 0);
        KeClearEvent(&Context.Received);
        PrepareTestIrp(Irp, &Done);
        Status = Dispatch->WskSendMessages(Sender, &First, 0, (PSOCKADDR)&Destination, 0, NULL, Irp);
        Status = WaitForTestIrp(Irp, &Done, Status);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status))
        {
            ok_eq_size(Irp->IoStatus.Information, 2);
            KeWaitForSingleObject(&Context.Received, Executive, KernelMode, FALSE, NULL);
            ok_eq_long(Context.Seen, 2);
        }
    }

Exit:
    if (ExtraMdl)
        IoFreeMdl(ExtraMdl);
    if (Mdl)
        IoFreeMdl(Mdl);
    if (Sender)
    {
        Dispatch = Sender->Dispatch;
        PrepareTestIrp(Irp, &Done);
        ok_eq_hex(WaitForTestIrp(Irp, &Done, Dispatch->WskCloseSocket(Sender, Irp)), STATUS_SUCCESS);
    }
    if (Receiver)
    {
        Dispatch = Receiver->Dispatch;
        PrepareTestIrp(Irp, &Done);
        ok_eq_hex(WaitForTestIrp(Irp, &Done, Dispatch->WskCloseSocket(Receiver, Irp)), STATUS_SUCCESS);
    }
    IoFreeIrp(Irp);
}

static VOID
TestTransportList(const WSK_PROVIDER_NPI *Provider)
{
    WSK_TRANSPORT Transports[32];
    SIZE_T Required = 0, Returned = 0;
    BOOLEAN Udp = FALSE, Tcp = FALSE;
    NTSTATUS Status;

    Status = Provider->Dispatch->WskControlClient(Provider->Client, WSK_TRANSPORT_LIST_QUERY,
                                                   0, NULL, 0, NULL, &Required, NULL);
    ok_eq_hex(Status, STATUS_BUFFER_OVERFLOW);
    if (Status != STATUS_BUFFER_OVERFLOW)
        return;
    ok(Required >= 2 * sizeof(WSK_TRANSPORT) && Required % sizeof(WSK_TRANSPORT) == 0,
       "Invalid transport table size %Iu\n", Required);
    if (skip(Required <= sizeof(Transports), "Transport table is %Iu bytes\n", Required))
        return;

    RtlFillMemory(Transports, sizeof(Transports), 0x5a);
    Status = Provider->Dispatch->WskControlClient(Provider->Client, WSK_TRANSPORT_LIST_QUERY,
                                                   0, NULL, 1, Transports, &Returned, NULL);
    ok_eq_hex(Status, STATUS_BUFFER_OVERFLOW);
    ok_eq_size(Returned, Required);
    ok_eq_ulong(*(const UCHAR *)Transports, 0x5a);

    Returned = 0;
    Status = Provider->Dispatch->WskControlClient(Provider->Client, WSK_TRANSPORT_LIST_QUERY,
                                                   0, NULL, sizeof(Transports), Transports, &Returned, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_size(Returned, Required);
    if (!NT_SUCCESS(Status) || Returned > sizeof(Transports))
        return;

    for (SIZE_T Index = 0; Index < Returned / sizeof(Transports[0]); ++Index)
    {
        const WSK_TRANSPORT *Entry = &Transports[Index];

        trace("Transport %u/%lu/%u version %#x provider {%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}\n",
              Entry->AddressFamily, Entry->Protocol, Entry->SocketType, Entry->Version,
              Entry->ProviderId.Data1, Entry->ProviderId.Data2, Entry->ProviderId.Data3,
              Entry->ProviderId.Data4[0], Entry->ProviderId.Data4[1], Entry->ProviderId.Data4[2],
              Entry->ProviderId.Data4[3], Entry->ProviderId.Data4[4], Entry->ProviderId.Data4[5],
              Entry->ProviderId.Data4[6], Entry->ProviderId.Data4[7]);
        if (Entry->AddressFamily != AF_INET && Entry->AddressFamily != AF_UNSPEC)
            continue;
        if (Entry->SocketType == SOCK_DGRAM && Entry->Protocol == IPPROTO_UDP)
            Udp = TRUE;
        if (Entry->SocketType == SOCK_STREAM && Entry->Protocol == IPPROTO_TCP)
            Tcp = TRUE;
    }

    ok(Udp, "IPv4 UDP is missing from the transport list\n");
    ok(Tcp, "IPv4 TCP is missing from the transport list\n");
    if (Returned < sizeof(Transports))
        ok_eq_ulong(((const UCHAR *)Transports)[Returned], 0x5a);
}

static NTSTATUS
TestControl(PDEVICE_OBJECT DeviceObject, ULONG ControlCode, PVOID Buffer, SIZE_T InLength, PSIZE_T OutLength)
{
    static const WSK_CLIENT_DISPATCH Dispatch = { MAKE_WSK_VERSION(1, 0), 0, NULL };
    WSK_CLIENT_NPI ClientNpi = { NULL, &Dispatch };
    WSK_REGISTRATION Registration;
    WSK_PROVIDER_NPI Provider;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(ControlCode);
    UNREFERENCED_PARAMETER(Buffer);
    UNREFERENCED_PARAMETER(InLength);
    UNREFERENCED_PARAMETER(OutLength);

    Status = WskRegister(&ClientNpi, &Registration);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return STATUS_SUCCESS;

    Status = WskCaptureProviderNPI(&Registration, WSK_INFINITE_WAIT, &Provider);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        WSK_REGISTRATION SecondRegistration;
        WSK_PROVIDER_NPI SecondProvider;
        ULONG TdiBehavior = WSK_TDI_BEHAVIOR_BYPASS_TDI;
        WSK_EVENT_CALLBACK_CONTROL Control = {
            (PNPIID)&NPI_WSK_INTERFACE_ID, WSK_EVENT_ACCEPT | WSK_EVENT_RECEIVE_FROM
        };

        TestTransportList(&Provider);
        Status = Provider.Dispatch->WskControlClient(Provider.Client, WSK_SET_STATIC_EVENT_CALLBACKS,
                                                     sizeof(Control), &Control, 0, NULL, NULL, NULL);
        ok_eq_hex(Status, STATUS_SUCCESS);
        Status = Provider.Dispatch->WskControlClient(Provider.Client, WSK_TDI_BEHAVIOR,
                                                     sizeof(TdiBehavior), &TdiBehavior, 0, NULL, NULL, NULL);
        ok_eq_hex(Status, STATUS_SUCCESS);

        Status = WskRegister(&ClientNpi, &SecondRegistration);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status))
        {
            Status = WskCaptureProviderNPI(&SecondRegistration, WSK_INFINITE_WAIT, &SecondProvider);
            ok_eq_hex(Status, STATUS_SUCCESS);
            if (NT_SUCCESS(Status))
            {
                ok(Provider.Client && SecondProvider.Client && Provider.Client != SecondProvider.Client,
                   "Provider did not return separate client objects\n");
                TestUdpCallbacks(&Provider, &SecondProvider);
                WskReleaseProviderNPI(&SecondRegistration);
            }
            WskDeregister(&SecondRegistration);
        }

        TestTransportList(&Provider);
        WskReleaseProviderNPI(&Registration);
    }
    WskDeregister(&Registration);
    return STATUS_SUCCESS;
}

NTSTATUS
TestEntry(PDRIVER_OBJECT DriverObject, PCUNICODE_STRING RegistryPath, PCWSTR *DeviceName, INT *Flags)
{
    UNREFERENCED_PARAMETER(DriverObject);
    UNREFERENCED_PARAMETER(RegistryPath);

    *DeviceName = L"WskControl";
    *Flags = TESTENTRY_BUFFERED_IO_DEVICE | TESTENTRY_NO_READONLY_DEVICE;
    KmtRegisterMessageHandler(0, NULL, TestControl);
    return STATUS_SUCCESS;
}

VOID
TestUnload(PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
}
