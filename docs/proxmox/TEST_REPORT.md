# Proxmox integration test report

Date: 2026-11-26

## Build

- Base revision: `588ba2311d93139a4a8eca0b0f9c6b27f454ca6c`.
- Work branch: `feature/proxmox-guest-integration`.
- Build trees: `output-Clang-amd64-debug` and `output-Clang-amd64-release`.
- Generic amd64 ISO build: PASS with the local compiler-runtime assembly target fix.
- Proxmox Debug build: PASS for `CCACHE_DISABLE=1 ninja -C output-Clang-amd64-debug liberntiso`, profile `proxmox-amd64-debug`, Clang 24.0.0.
- Proxmox Release build: PASS for `CCACHE_DISABLE=1 ninja -C output-Clang-amd64-release liberntiso`, profile `proxmox-amd64`, Clang 24.0.0.
- Current Debug artifact: `LiberNT-Proxmox-amd64-debug.iso`, 608002048 bytes, SHA-256 `e1cd5a7ce31364a3a37c0c371ddd408d35d51bf01328d2e529d3a6cd38c7a7d5`.
- Current Release artifact: `LiberNT-Proxmox-amd64.iso`, 520067072 bytes, SHA-256 `2a4acddb1730f4e6e086f8a610f2579254220fcbe090bab091880f2b5d0b4219`.
- Release `sha256sum -c`: PASS. ISO listing contains `Windows/system32/drivers/vioscsi.sys` and `Windows/inf/vioscsi.inf`.
- Both manifests record commit `e41bcdf13e4d0467e5eedd3dd694f44d5ccd921d` and `source_dirty=true`.
- Both builds include the local compiler-runtime fix in `sdk/tools/cxx-runtime/build-cxx-runtime.py`.
- `cppcheck`: NOT RUN; the executable is not installed on this system.

## Runtime and integration checks

| Check | Result | Evidence |
|---|---|---|
| Generic ISO under QEMU | PASS | OVMF started the boot loader and the amd64 kernel started all four virtual CPUs. |
| Proxmox Debug ISO under QEMU | PASS on an earlier artifact | QEMU 6.2, TCG, q35, OVMF, 4 vCPUs and 4096 MiB RAM; the amd64 kernel started all four virtual CPUs. The current Debug ISO was built but not rerun in a VM. |
| Proxmox Release ISO boot, current SHA-256 `2a4acddb…` | PASS | QEMU 6.2, TCG, q35, OVMF, 4 vCPUs and 4096 MiB RAM reached the live desktop. |
| VirtIO SCSI Setup enumeration, current Release ISO | PASS | Setup listed `Drive 0 Unallocated Space`, 32.0 GB, `QEMU HARDDISK · SAS · 32.0 GB · GPT`. Controller `1AF4:1048`, one request queue, dedicated I/O thread. |
| VirtIO SCSI installation and first boot, current Release ISO SHA-256 `2a4acddb1730f4e6e086f8a610f2579254220fcbe090bab091880f2b5d0b4219` | PASS | Setup created EFI FAT32 and NTFS partitions and completed installation to the 32 GiB QCOW2 disk. |
| Boot from installed VirtIO SCSI disk | PASS twice | The CD was ejected. OVMF selected `LiberNT Boot Manager` at `HD(...)/EFI/LiberNT/Boot/bootmgfw.efi`; both the first boot and a warm reset reached the Administrator desktop. |
| VirtIO SCSI filesystem write/read integrity | PASS, bounded test | In the installed guest, copied the 4407296-byte `ntoskrnl.exe` to test file A, compared A byte-for-byte with the source, copied to file B, and ran eight repeated source-to-B copy plus `fc /b` cycles. Three extra read comparisons and post-warm-reboot comparisons also reported `FC: no differences encountered`; both files retained the same size. This is not a long-duration stress test. |
| VirtIO SCSI I/O and flushes during install, repeated copies, comparisons and reboot | PASS | Final QEMU block statistics: 412141568 bytes read, 757515776 bytes written, 2026 flushes, zero failed read, write or flush operations. `qemu-img info` reported the QCOW2 test disk as not corrupt. |
| QEMU short smoke script, TCG | INCONCLUSIVE by timeout | Its 28-second wall-clock limit stopped the VM during EFI file loading. A direct QMP run continued past that point and reached the live desktop and Setup disk list. |
| QEMU short smoke script, KVM | INCONCLUSIVE by timeout | The 28-second check did not observe all four CPUs starting. This does not establish a SCSI driver failure. The separate Release KVM reference VM remains paused for investigation of its earlier boot stall. |
| Dedicated Proxmox VM | NOT RUN | A dedicated Proxmox guest was unavailable. |
| VirtIO network DHCP/DNS/TCP | NOT RUN | Guest binding and traffic were not checked. |
| RDP TLS/authentication/desktop | NOT RUN | RDP work remains separate; the optional service is disabled by default. |
| QEMU Guest Agent RPCs | BLOCKED | No guest agent or VirtIO serial transport was found in the source inventory. |
| Offline installation | PASS in TCG | Network access was restricted; optional downloads and driver searches were skipped during first-run setup. The installed desktop appeared. |

The current Release ISO (`2a4acddb…`) completed the full installation, two boots and filesystem read/write test. The Debug build includes the cleanup of unused local variables required by its `-Werror` checks. Test commands used the guest's `copy /b` and `fc /b` utilities; the VM was shut down cleanly after the test.
