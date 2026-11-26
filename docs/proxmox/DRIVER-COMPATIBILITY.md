# Proxmox driver compatibility inventory

This inventory records source, packaging and local QEMU results.

| Device/function | Source and packaging | Current evidence | Missing validation |
|---|---|---|---|
| VirtIO common PCI/ring support | `sdk/lib/drivers/virtio/` | Library is used by `netkvm` and the new `vioscsi` miniport. | Audit transport, DMA, queue reset and feature negotiation against current VirtIO specifications. |
| VirtIO Block | `drivers/storage/port/vioblk/` | INF matches transitional `1AF4:1001` and modern `1AF4:1042`. Registered boot-start. Prior QEMU q35/OVMF TCG tests initialized a modern 32 GiB disk with MSI-X; install and boot passed on VirtIO Block. | Verify flush, discard, reset and I/O integrity. |
| VirtIO SCSI | `drivers/storage/port/vioscsi/`, packaged as `vioscsi.sys` and `vioscsi.inf`; boot-start registration is limited to the Proxmox system hive. | Built for amd64 Proxmox profiles. INF matches transitional `1AF4:1004` and modern `1AF4:1048`. Current Release ISO passed Setup enumeration, installation, two boots and repeated guest file write/read comparisons on one 32 GiB modern SCSI disk. | Dedicated Proxmox validation, broader I/O stress, reset/recovery, multiqueue, hotplug and broader controller coverage. |
| VirtIO network | `drivers/network/dd/netkvm/` | CMake stages driver and INF; current INF lists legacy `1AF4:1000` and modern `1AF4:1041` device IDs. | Confirm IDs against implemented transport and test DHCP, DNS, TCP, throughput, reset and multiqueue behavior. |
| QEMU standard VGA | `drivers/directx/qemuvga/` | Driver and INF exist for `1234:1111`; INF labels the display as secondary. | Verify primary display selection and usable desktop under OVMF/QEMU. |
| VirtIO serial | No guest driver found in the source inventory. | No `vioserial`/VirtIO serial implementation found. | Implement and test transport before the guest agent. |
| QEMU Guest Agent | No implementation found in the source inventory. | No `org.qemu.guest_agent.0` endpoint or RPC service found. | Implement protocol, command policy, lifecycle and host integration tests. |

`drivers/network/dd/netkvm/netkvm.inf` carries vendor-origin metadata and a 2019 driver version; the exact source revision and license obligations must be verified before redistributing a Proxmox image. `sdk/lib/drivers/virtio/LICENSE` must also be reviewed and included in release notices.

## VirtIO SCSI source and scope

The source reference is [virtio-win at `29d00787ba05bdebd76aa483a543b7e5addf702c`](https://github.com/virtio-win/kvm-guest-drivers-windows/tree/29d00787ba05bdebd76aa483a543b7e5addf702c/vioscsi). The upstream driver directory carries a BSD 3-Clause license. Its INF lists the transitional PCI ID `1AF4:1004` and modern ID `1AF4:1048` with a boot-start StorPort service.

The port builds as a native amd64 PE and imports `storport.sys` and `ntoskrnl.exe`. It uses LiberNT's VirtIO transport and StorPort headers. WMI and WPP tracing were excluded because the corresponding local headers/tracing integration are unavailable; several upstream diagnostic IOCTL and CDB-name paths were also omitted. These omissions do not prevent the tested one-controller, one-disk path, but they are not parity with all upstream diagnostics.

The first supported target is one modern PCI controller, one request queue and one disk. The implementation forwards SCSI requests through the VirtIO SCSI request queue and supports the single-queue controller used by the QEMU test. The Proxmox profile alone stages the boot-start registry entry in `image/data/hivesys_proxmox.inf`, so generic profiles do not register a driver absent from their images.

The test configuration was QEMU 6.2, TCG, q35, OVMF, 4 vCPUs and 4096 MiB RAM. The modern controller ID was `1AF4:1048`; one 32 GiB disk used a single request queue and a dedicated I/O thread. Setup reported `QEMU HARDDISK · SAS · 32.0 GB · GPT`. Installation to QCOW2 completed, the boot CD was ejected, and two boots reached the desktop. A 4407296-byte guest file was copied repeatedly, compared byte-for-byte against its source and reread after a warm reboot; QEMU reported no failed I/O or flush operations. See [the test report](TEST_REPORT.md) for artifact hashes and limits. A VM run proves only this configuration; it does not prove behavior on dedicated Proxmox hardware.
