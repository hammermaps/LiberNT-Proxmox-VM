# QEMU Guest Agent integration

## Scope

The first supported configuration is the amd64 Proxmox profile with one VirtIO Serial device and the named host port `org.qemu.guest_agent.0`. The guest image must contain both a VirtIO Console driver and a Windows service that speaks the QEMU Guest Agent JSON protocol over that port.

The initial command set is `guest-sync-delimited`, `guest-ping`, `guest-info`, `guest-network-get-interfaces`, and `guest-shutdown` with `halt`, `powerdown`, and `reboot` modes. The service must reject every command outside this allowlist. File access, process execution, password changes, suspend, and filesystem freeze/thaw remain unavailable.

## Components

### VirtIO Console transport

The Proxmox amd64 profile now builds and stages a KMDF PCI driver for VirtIO Console. It negotiates the multiport feature, configures the control and per-port virtqueues, and discovers the port by its UTF-8 name. The first QEMU boot test confirmed discovery of `org.qemu.guest_agent.0` and reached the desktop. Bidirectional byte-stream I/O, port add/remove, cancellation, reset and teardown still need targeted tests before the transport is complete.

The shared `sdk/lib/drivers/virtio` library supplies split-ring operations. The Proxmox-only `sdk/lib/drivers/virtio/wdf` adapter supplies the WDF/PCI integration used by this driver; the StorPort-specific setup in `vioblk` and `vioscsi` is not used by the KMDF function driver.

### Guest service

The dedicated Win32 service is built for the Proxmox image only. It opens the named port after the transport publishes it, accepts delimited synchronization requests from the QEMU host, parses one JSON request at a time, and writes CRLF-terminated JSON responses. Successful `guest-shutdown` requests do not receive a response, as required by QEMU's protocol.

The implementation reports only its supported commands in `guest-info`. Network details come from the system IP Helper API. Shutdown and reboot use `InitiateSystemShutdownExW` with the shutdown privilege, a zero timeout and forced application closure; successful requests are asynchronous and do not send a success response. Malformed requests and unsupported commands return protocol errors without executing a fallback action.

The generic profile must not register the service or the VirtIO Console driver. The Proxmox system hive registers the service for automatic startup; the service retries the named port until the transport publishes it. The QEMU host is the protocol client and issues `guest-sync-delimited` on connection and after timeouts; the guest service answers that request with the required sentinel.

## Integration order

1. Implement and build the VirtIO Console driver and INF. Done for amd64 Proxmox profiles.
2. Verify named-port discovery and bidirectional byte-stream I/O with a guest client and host-side QEMU chardev test. Discovery, delimited sync and RPC request/response traffic are verified; reconnect/reset and teardown tests remain open.
3. Implement and build the service and its bounded JSON parser/serializer. Build, Proxmox ISO packaging and runtime checks for sync, ping, agent info, IP enumeration, unsupported commands and reboot are verified.
4. Package and auto-start both components in the Proxmox profile. Registration, ISO staging and startup after reboot are verified; generic-image exclusion has not been checked in this run.
5. Test `guest-ping`, IP enumeration, and reboot through QEMU Guest Agent/QMP. Reboot is verified; `halt` and `powerdown` have not been tested separately. Keep the agent disabled in generic images and keep unimplemented RPCs rejected.

## References

- [OASIS VirtIO 1.2, Console Device](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html)
- [QEMU Guest Agent protocol reference](https://www.qemu.org/docs/master/interop/qemu-ga-ref.html)
- [QEMU Guest Agent transport configuration](https://www.qemu.org/docs/master/interop/qemu-ga.html)
- [virtio-win vioserial source](https://github.com/virtio-win/kvm-guest-drivers-windows/tree/master/vioserial), BSD-3-Clause; use as a behavior reference and verify each API against LiberNT headers.
