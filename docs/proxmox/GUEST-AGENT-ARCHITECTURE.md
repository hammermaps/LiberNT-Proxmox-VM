# QEMU Guest Agent integration

## Scope

The first supported configuration is the amd64 Proxmox profile with one VirtIO Serial device and the named host port `org.qemu.guest_agent.0`. The guest image must contain both a VirtIO Console driver and a Windows service that speaks the QEMU Guest Agent JSON protocol over that port.

The initial command set is `guest-sync-delimited`, `guest-ping`, `guest-info`, `guest-network-get-interfaces`, and `guest-shutdown` with `halt`, `powerdown`, and `reboot` modes. The service must reject every command outside this allowlist. File access, process execution, password changes, suspend, and filesystem freeze/thaw remain unavailable.

## Components

### VirtIO Console transport

The Proxmox amd64 profile now builds and stages a KMDF PCI driver for VirtIO Console. It negotiates the multiport feature, configures the control and per-port virtqueues, and discovers the port by its UTF-8 name. The first QEMU boot test confirmed discovery of `org.qemu.guest_agent.0` and reached the desktop. Bidirectional byte-stream I/O, port add/remove, cancellation, reset and teardown still need targeted tests before the transport is complete.

The shared `sdk/lib/drivers/virtio` library supplies split-ring operations. The Proxmox-only `sdk/lib/drivers/virtio/wdf` adapter supplies the WDF/PCI integration used by this driver; the StorPort-specific setup in `vioblk` and `vioscsi` is not used by the KMDF function driver.

### Guest service

Add a dedicated Win32 service to the Proxmox image only. It opens the named port after the transport publishes it, performs delimited synchronization on connection and after timeouts, parses one JSON request at a time, and writes one JSON response per line.

The service reports only commands it actually implements in `guest-info`. Network details come from the system IP Helper API. Shutdown and reboot use the operating system's documented shutdown path with the required privilege; successful shutdown is asynchronous and does not send a success response. Malformed requests and unsupported commands return protocol errors without executing a fallback action.

The generic profile must not register the service or the VirtIO Console driver. The Proxmox system hive registers the service for automatic startup after its transport is available.

## Integration order

1. Implement and build the VirtIO Console driver and INF. Done for amd64 Proxmox profiles.
2. Verify named-port discovery and bidirectional byte-stream I/O with a guest client and host-side QEMU chardev test. Discovery is verified; byte-stream I/O remains open.
3. Implement and build the service and its bounded JSON parser/serializer.
4. Package and auto-start both components in the Proxmox profile.
5. Test `guest-ping`, IP enumeration, halt, and reboot through QEMU Guest Agent/QMP. Keep the agent disabled in generic images and keep unimplemented RPCs rejected.

## References

- [OASIS VirtIO 1.2, Console Device](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html)
- [QEMU Guest Agent protocol reference](https://www.qemu.org/docs/master/interop/qemu-ga-ref.html)
- [QEMU Guest Agent transport configuration](https://www.qemu.org/docs/master/interop/qemu-ga.html)
- [virtio-win vioserial source](https://github.com/virtio-win/kvm-guest-drivers-windows/tree/master/vioserial), BSD-3-Clause; use as a behavior reference and verify each API against LiberNT headers.
