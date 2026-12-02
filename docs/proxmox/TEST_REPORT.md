# Proxmox integration test report

## Results from 2026-11-26

### Build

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

### Runtime and integration checks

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
| QEMU short smoke script, KVM | INCONCLUSIVE by timeout | The 28-second ISO check did not observe all four CPUs starting. See the follow-up below for the installed-system KVM test. |
| Dedicated Proxmox VM | NOT RUN | A dedicated Proxmox guest was unavailable. |
| VirtIO network DHCP/DNS/TCP | NOT RUN | Guest binding and traffic were not checked. |
| RDP TLS/authentication/desktop | NOT RUN | RDP work remains separate; the optional service is disabled by default. |
| QEMU Guest Agent RPCs | BLOCKED | No guest agent or VirtIO serial transport was found in the source inventory. |
| Offline installation | PASS in TCG | Network access was restricted; optional downloads and driver searches were skipped during first-run setup. The installed desktop appeared. |

The Release ISO from this run (`2a4acddb…`) completed the full installation, two boots and filesystem read/write test. Test commands used the guest's `copy /b` and `fc /b` utilities. The VM shut down cleanly after the test.

## Installed VirtIO SCSI system on KVM, 2026-12-01

- Tested the existing 32 GiB QCOW2 installation with a locally built amd64 Release kernel on `97a0104af397d80edb76ee0dad27df3b0e5522d3` plus working tree changes. The test disk and build kernel matched SHA-256 `783f58c116a7ea9caf74aaa9c0c8c1c81da9bbacb8bdc3d5cc487998b1ca50e9`.
- The baseline stopped at the boot logo. GDB showed the PnP worker ready on CPU 0 with two DPCs pending. After the amd64 interrupt dispatcher was changed to issue APIC EOI before restoring CR8, the installed system reached the desktop on QEMU 6.2 KVM with q35, OVMF, four vCPUs, 4096 MiB RAM, one VirtIO SCSI request queue with an I/O thread, and a VirtIO NIC. A QEMU 8.2 KVM run with the same EOI ordering also reached the desktop.
- Guest `copy /b` and `fc /b` verified 4,407,296 bytes on VirtIO SCSI. The guest shut down within 18.7 seconds of launch. A host read of the NTFS test disk after shutdown verified identical SHA-256 hashes for the source and copy.
- Kernel targets built for amd64 Debug and Release, i386 Release, and arm64 Release. The installed-system run used the amd64 Release kernel. Windows 11 comparison, fresh KVM installation, dedicated Proxmox testing, and longer storage stress remain open.
- Rebuilt the amd64 Proxmox ISOs and verified both generated SHA-256 files. Release: `597b0b989151513891856763cf0a27ca864b3a88fd306cac66b5a75cac706323` (520,067,072 bytes). Debug: `d0498bfb6f35149a30f654a4a3e7947a9a114b1437925c5de17e7d49c28d8ece` (608,006,144 bytes). The Release ISO contains the kernel tested above.
- The Debug ISO started all four vCPUs and registered Program Manager in a 30-second KVM boot from CD without a storage test disk. The log shows `Vad != NULL` assertions in `ntos/mm/vm/vmops.c:1258`, so this run does not qualify as a clean Debug boot.
- A separate crash-dump failure was observed after a debugger-induced single-step exception. Storport passed a dump request to `HwStartIo` without the scatter/gather data expected by VirtIO SCSI. The dump path needs a separate fix and validation.
