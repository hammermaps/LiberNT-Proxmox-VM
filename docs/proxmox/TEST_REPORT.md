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

## Follow-up from 2026-12-02

- Rebuilt the amd64 Debug and Release Proxmox ISOs and the amd64 Release kernel with `CCACHE_DISABLE=1`.
- Updated the existing installed test disk offline with the Release kernel (SHA-256 `783f58c116a7ea9caf74aaa9c0c8c1c81da9bbacb8bdc3d5cc487998b1ca50e9`) and Storport (SHA-256 `e7ae41be99bd9584d4586feb8e55e8babff1f537df46d0c0896cec72ad4d1bb9`). The disk was not mounted by a VM during the update.
- QEMU 6.2 KVM booted the installed VirtIO SCSI system with q35, OVMF, four vCPUs, 4096 MiB RAM, one SCSI request queue, an I/O thread, and an isolated user network. The desktop appeared. The monitor later reported CPU0 halted in the idle loop; this was the desktop idle state, not a boot stall.
- In the guest, copied `C:\Windows\system32\ntoskrnl.exe` to `C:\kvmscsi.bin`; `fc /b` reported no differences. After normal guest shutdown, host-side SHA-256 values for both NTFS files matched the kernel hash above. `ntfsfix --no-action` and `qemu-img check` reported no errors.
- The guest bound `Red Hat VirtIO Ethernet Adapter` and received `10.0.2.15/24` by DHCP, with DNS server `10.0.2.2`. `nslookup example.com` timed out while QEMU user networking was restricted. No TCP transfer was tested, and this result does not establish DNS behavior on Proxmox or an unrestricted network.
- Rebuilt Debug ISO KVM boot still produced repeated `Vad != NULL` assertions at `ntos/mm/vm/vmops.c:1258`, then bugchecked with stop `0x23` after a GPF in `FsRtlpCheckOplockInternal` during a FastFAT create path. Debug boot remains failed and this follow-on fault is under investigation.
- The Storport dump path constructs the extended SRB format used by the registered miniport. An initial direct `HwBuildIo` call was removed after tracing `KdpWriteCrashDump` through `KfRaiseIrql(HIGH_LEVEL)`: Microsoft documents `HwBuildIo` at `DISPATCH_LEVEL`. The VirtIO SCSI miniport now performs its own request preparation in `HwStartIo` when called above `DISPATCH_LEVEL`. This has not been exercised by a real crash dump and is not considered fixed yet.
- `cppcheck` was run on the changed C files from a filtered amd64 Debug compile database. It reported parser errors in generated `ntiologc.h` and SDK `wtypes.h`; it reported no findings in the changed files. The raw Ninja compile database contains unescaped terminal control characters and unrelated missing generated entries, so the filtered database was used.
- Still not run: fresh KVM installation, dedicated Proxmox hardware, a sustained storage stress run, TCP transfer, Windows 11 comparison, and a real crash-dump write/readback.

## Follow-up after the Debug VAD assertion change, 2026-12-02

- `MiSetVadNoChange` now asserts that a VAD exists when setting `NoChange=TRUE`; clearing `NoChange` tolerates an already absent VAD. The Debug ISO was rebuilt with this source.
- The rebuilt Debug ISO (`cd7a8f2ad6d5880c2dbd443042619907b53f30616e9e6a8ce719f1a85caa65f7`) booted under QEMU 6.2 KVM with q35, OVMF, four vCPUs and 4096 MiB RAM. Program Manager registered, and the serial log had no `Vad != NULL` assertion or stop `0x23`. The captured screen showed the desktop. The previous `FsRtlpCheckOplockInternal` GPF did not recur; its root cause is not established.
- amd64 Release, i386 Release, and arm64 Release kernel targets rebuilt successfully after the MM change. The Release ISO was rebuilt and its SHA-256 is `5271929ef4ab9c4697bd3307e0ff68eee4252787ad62c66045fe0d3c1334832f` (520,067,072 bytes). Its current kernel SHA-256 is `3ea71512657cc9c6f9a1985f4016085053ada50ae90b24621832d5f4cfce6cd0`; this exact kernel was not boot-tested.

## Follow-up after Storport dump-path review, 2026-12-02

- Storport and VirtIO SCSI built for amd64 Debug and Release. Storport also built for i386 Release and arm64 Release; this build configuration has no i386 or arm64 `vioscsi` target.
- Rebuilt Debug and Release Proxmox ISOs. Release SHA-256: `d0dc78c224eaf508f569ce8eb5e0123b2ae033c3ab9229c3872e95fd6b19517c`; Debug SHA-256: `e5e266fde1e710665d9d4b250bd74c7a6034e7c71ccbecf5fafa15544d42267e`.
- The Release ISO booted under QEMU 6.2 KVM with q35, OVMF, four vCPUs, 4096 MiB RAM, the existing VirtIO SCSI test disk, and restricted user networking. The screenshot showed the desktop. `qemu-img check` found no errors in the test disk. This confirms the ordinary ISO boot path only.
- Source review found the earlier direct `HwBuildIo` call would run at `HIGH_LEVEL`: `ntos/ke/crash.c` raises to `HIGH_LEVEL` before calling `KdpWriteCrashDump`, while Microsoft's `HW_BUILDIO` contract specifies `DISPATCH_LEVEL`. The code now routes dump-mode request preparation through the VirtIO miniport's `HwStartIo` path. The current dump-mode branch and crash-dump write/readback remain untested; a real bugcheck dump test is still required.
- IRQL reference: [Microsoft `HW_BUILDIO` contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/storport/nc-storport-hw_buildio) and [crash dump miniport restrictions](https://learn.microsoft.com/en-us/windows-hardware/drivers/storage/restrictions-on-miniport-drivers-that-manage-the-boot-drive).
- Remaining: fresh KVM installation, dedicated Proxmox VM, sustained storage stress, TCP transfer, Windows 11 comparison, and crash-dump write/readback. Artifact license review and independent rebuild are also open.

## Follow-up after master update and KVM checks, 2026-12-02

- Merged fetched `origin/master` at `2ff5d16d56ecf3df152f9ca308729ca3170f52ac` into the feature branch. Its `MiSetVadNoChange` implementation treats a missing VAD as a benign no-op; the earlier assertion-based build and run above predate this merged source.
- Booted the existing installed amd64 test disk with QEMU 6.2 KVM, q35, OVMF, four vCPUs, 2048 MiB RAM, VirtIO SCSI and a restricted user network. The desktop appeared. The attached raw apps disk did not become a guest volume, so the crash-test utility was copied offline to the existing test disk.
- Started the user-mode `NtRaiseHardError` trigger from `C:\dumpbug.exe`. The screen showed VirtIO SCSI `WRITE` and `SYNCHRONIZE_CACHE` activity during the stop. After a subsequent boot, no `MEMORY.DMP` or minidump was present, so dump creation and readback did not pass.
- `ntfsfix --no-action` processed the test NTFS volume successfully, and `qemu-img check` found no QCOW2 errors after the run. These checks do not prove crash-dump integrity.
- Booted the Release ISO and opened Setup on a blank 32 GiB VirtIO SCSI disk. Setup enumerated the target and displayed its system-partition confirmation. The disk remained blank (`17 KiB` QCOW2 allocation), so a fresh KVM installation was not completed.
- These KVM artifacts were built before the master merge. Rebuild and rerun against the merged source before treating them as validation of the updated branch.

## Follow-up after rebuild and KVM installation attempt, 2026-12-02

- Rebuilt the amd64 Release ISO with `CCACHE_DISABLE=1 ninja -C output-Clang-amd64-release liberntiso`. SHA-256: `f2e7953f9544f32aaf2e14fc28ba0b9012febda6547d73fc00cf5e9dcf6de359`.
- Rebuilt `ntoskrnl` and `storport` in the existing i386 Release and arm64 Release build directories with `CCACHE_DISABLE=1`. Both completed successfully; the amd64 ISO build above includes the Release kernel and storage components.
- Booted the rebuilt Release ISO under QEMU KVM with q35, OVMF, four vCPUs, 2048 MiB RAM, VirtIO SCSI and the existing 32 GiB QCOW2 test disk. Setup launched from `d:\amd64\libernt.exe` and enumerated Drive 0 as a 32 GiB SAS/GPT disk. Its ready-to-install summary specified a 100 MiB FAT32 system partition and a 31.9 GiB NTFS target partition.
- Confirmed the setup agreement and started file copying; the screen showed `Copying gdi32.dll`. The `vm_monitor.py` run used the required `--timeout 30 --stall 6` limits and stopped before setup completed. QEMU reported no VM error; this is an installation-in-progress result, not a completed installation or boot test.
- After the run, `qemu-img check` reported no image errors. The test disk contains 67.3 MiB of allocated data. A QEMU `savevm` checkpoint was unavailable because the writable OVMF `pflash1` device does not support snapshots, so installation could not be resumed across monitor runs.
- Still not verified: completion of file copy, finalization/reboot, and boot from the newly installed disk.

## Follow-up after Release ISO refresh, 2026-12-03

- Rebuilt `LiberNT-Proxmox-amd64.iso` from the existing Release build tree with `CCACHE_DISABLE=1`. SHA-256: `8b9ac17c7facd9fd357ee4c4f93340831c1dd2be8a56ec2f58f2db955e043454` (616953856 bytes). Manifest commit: `8f17c8943992c8f1451d0bc0f9d83d5bc1142be8`; `source_dirty=true`.
- Booted this exact ISO with QEMU 6.2 KVM, q35, OVMF, four vCPUs, 4096 MiB RAM, restricted user networking, the existing 32 GiB `proxmox-test.qcow2` attached through one-queue VirtIO SCSI with an I/O thread, and the fixed raw apps image read-only. The screen reached the live desktop. At the 30-second monitor limit CPU0 was halted in the idle loop (`HLT=1`); this was not a boot stall.
- The serial log stopped at EFI boot progress and contained no guest SCSI enumeration. No Setup disk list or installer completion was observed, so current-artifact SCSI enumeration and a fresh installation remain unverified. The test QCOW2 remained 161742848 bytes with its prior timestamp; after QEMU exited, `qemu-img check` reported no image errors.
- The build and desktop boot validate the artifact and ordinary ISO boot only. They do not validate installation, installed-disk boot, the Storport target-scan fix, or crash-dump write/readback.

## Follow-up crash-dump test, 2026-12-03

- The existing installed-system test disk contains `C:\dumpbug.exe`. Before testing, its `ntoskrnl.exe`, `storport.sys`, `vioscsi.sys`, and `kdcom.dll` were replaced with the current amd64 Release build; their on-disk SHA-256 values matched the build outputs. The `kdcom.dll` update was required because the current kernel imports `KdQueryDebugLink`, which the disk's older copy did not export.
- Booted the installed disk with QEMU 6.2 KVM, q35, OVMF, four vCPUs, one-queue VirtIO SCSI with an I/O thread, and the required `vm_monitor.py --timeout 30 --stall 6`. QMP keyboard attempts tried to invoke the existing dump trigger; VirtIO SCSI WRITE activity appeared on screen, but no trigger launch or bugcheck was confirmed. A second diagnostic run used 1024 MiB RAM; the reference-profile run used 4096 MiB.
- After a subsequent 4096 MiB boot, no `MEMORY.DMP` or other `.dmp` file was present. The VM returned to the idle desktop, `ntfsfix --no-action` processed the NTFS volume successfully, and `qemu-img check` reported no image errors.
- Result at the time: crash-dump write/readback was not validated. The monitor timed out at 30 seconds, but the trigger was not confirmed, so no conclusion about dump duration or storage behavior could be drawn. The SCSI writes alone are not evidence of a dump; this remains open.

## Investigation of the absent dump, 2026-12-03

- The on-disk `dumpbug.exe` hash matches the inspected test binary. It first enables `SeShutdownPrivilege`, then calls `NtRaiseHardError`; a privilege failure only displays an error dialog and does not bugcheck.
- QMP screenshots show the earlier input did not reliably submit the trigger: the fast attempt entered only `c:\dum`, and later attempts left the command in the Task Manager dialog or sent input while the VM was still at the UEFI screen. The desktop remained idle (`CPU0 HLT=1`); no bugcheck was confirmed. `lastboot.log` and `prevboot.log` also retain timestamps from 2026-12-01.
- Therefore the earlier SCSI writes cannot be attributed to crash dumping, and the 30-second limit was not shown to be the cause. The VirtIO dump path has not yet been exercised, so these runs establish neither a Storport/VirtIO failure nor a pass. A valid run must confirm that `dumpbug.exe` starts, passes its privilege check, and reaches a bugcheck before interpreting dump I/O.

## Follow-up crash-dump trigger, 2026-12-03

- Opened Task Manager's file picker, navigated to `C:\`, selected the on-disk `dumpbug.exe`, and started it. The launch dialog closed and the guest entered the kernel crash path; the display then showed repeated Storport/VioSCSI `SCSIOP_WRITE` activity. This confirms the crash-dump storage path was reached, unlike the earlier keyboard-only attempts.
- Ran the current amd64 Release kernel, Storport and VioSCSI on the existing installed disk under QEMU 6.2 KVM, q35/OVMF, 4 vCPUs and 4096 MiB RAM. The dump remained active for over eight minutes without reaching a completion/reboot screen. I stopped the VM after the run made only slow incremental disk writes; this does not establish a driver failure by itself.
- After stopping QEMU, `qemu-img check` reported no image errors; `ntfsfix --no-action` processed the NTFS partition successfully. A read-only mount of the system partition found no `MEMORY.DMP` or other `.dmp` file. The QCOW2 grew from 693698560 to 752943104 bytes during the run, but no complete dump was available for validation or readback.
- Result: dump-path entry and VirtIO SCSI writes are confirmed; successful dump completion and readback are still unverified. A lower-memory diagnostic run or a faster dump-write path is needed to finish the end-to-end check.

## VirtIO Serial transport, 2026-12-03

- Built the Proxmox amd64 Debug profile with `CCACHE_DISABLE=1 ninja -C output-Clang-amd64-debug vioserial`, then rebuilt `liberntiso`. The full ISO target also rebuilt its i386 WoW64 and amd64 dependencies; it completed successfully.
- The resulting `LiberNT-Proxmox-amd64-debug.iso` is 742793216 bytes with SHA-256 `64924f752202321ec38571e069e5c7412e28a0c067eddfa2e4150373daf912cb`. Its manifest records commit `4ec0a8bcf9a3784adb53560627534e48fbef6bc9` and `source_dirty=true`. The staged driver SHA-256 is `923f1a1b86c4e45fc338929e97b8651a09dfbe7361a089cf4f1e0eb9114a87d1`.
- Booted this ISO under QEMU 6.2 KVM with q35, OVMF, four vCPUs, 4096 MiB RAM, `virtio-serial-pci`, and a host port named `org.qemu.guest_agent.0`. The serial log records `VIOSerialPortEvtDeviceD0Entry`, creation of the named port and completion of device initialization. The captured screen showed the LiberNT desktop with Task Manager open. No bugcheck was observed.
- `vm_monitor.py` ended the run at its required 30-second limit (exit 124). The screenshot confirms that this was a completed desktop boot, not a boot stall. The log also contains `VIOSerialAddInBuf cannot add_buf` while the driver fills its receive queue; queue initialization continued, the named port was created, and the desktop appeared. This queue-full diagnostic should be reviewed separately if it recurs during I/O.
- Result: driver packaging, load, QEMU port discovery and desktop boot pass in this VM configuration. No guest client exercised reads/writes, and no QEMU Guest Agent RPC service exists yet. Byte-stream I/O, reconnect/reset, Windows 11 comparison and dedicated Proxmox hardware remain untested.

## QEMU Guest Agent and VirtIO Serial RPC test, 2026-12-04

- Built `qemuga` and `liberntiso` in the existing amd64 Debug tree with `CCACHE_DISABLE=1`. ISO: `LiberNT-Proxmox-amd64-debug.iso`, 882329600 bytes, SHA-256 `136279163652e5feb0929948ee73e9c6105b78f183be26ed9572af27ae156aba`. Manifest base commit: `229629dedc764d59f07a99edccfeec84325bf589`; `source_dirty=true` for the shutdown fix.
- The updated ISO's `windows/system32/qemuga.exe` and the executable applied to the installed test disk both hash to `b7f113fd2142329fe9838982fc45596ee28a266d70b823246d5a402e4e087259`. The installed disk was updated offline while no VM was using it; a full Setup upgrade from this refreshed ISO was not repeated.
- Before the fix, `guest-shutdown` returned `GenericError: the operating system rejected the shutdown request`. Source review showed the service was calling `ExitWindowsEx`; the QGA service runs as LocalSystem and should request system shutdown through the system shutdown API. The service now calls `InitiateSystemShutdownExW` with the enabled shutdown privilege, zero timeout, forced application closure, and a planned OS reason.
- QEMU 6.2 KVM configuration: q35, OVMF, `-cpu host`, 4 vCPUs, 4096 MiB RAM, 32 GiB existing VirtIO-SCSI QCOW2, one SCSI queue with an I/O thread, VirtIO NIC on restricted user networking, and VirtIO Serial port `org.qemu.guest_agent.0`.
- `vm_monitor.py --timeout 30 --stall 6` run: guest-sync-delimited returned the matching ID; `guest-ping`, `guest-info`, and `guest-network-get-interfaces` returned valid responses. The interface query reported `10.0.2.15/24` and MAC `52:54:00:12:34:56`. The reboot request was accepted without a QGA success response, and the monitor observed a clean QEMU exit under its no-reboot policy.
- Added and ran `scripts/test_qga_reboot.py --qga-socket /tmp/libernt-qga.sock --qmp-socket /tmp/libernt-vm-monitor/qmp.sock --timeout 30` with guest reboot enabled in QEMU. QMP reported `RESET` with `guest=true` and reason `guest-reset`; after the reset, the guest agent answered a fresh delimited sync and ping, and QMP reported the VM running. This verifies the QGA service restarted after reboot over VirtIO Serial.
- `qemu-img check` reported no errors after the test. The VM test disk remains the existing 32 GiB `proxmox-scsitest.qcow2`.
- Not run: a full Setup upgrade using the refreshed ISO, Windows 11 baseline comparison, separate `halt` and `powerdown` calls, generic-image exclusion check, dedicated Proxmox integration, and serial port reconnect/teardown stress. The i386 build has no `qemuga` target because the service is configured only for amd64 Proxmox; non-amd64 kernel builds were not completed. The QGA protocol defines successful guest-shutdown as asynchronous and without a success response; Microsoft's shutdown API likewise documents that a successful return only means the request was accepted, not that shutdown is guaranteed ([QEMU QGA protocol](https://www.qemu.org/docs/master/interop/qemu-ga-ref.html), [Microsoft `InitiateSystemShutdownExW`](https://learn.microsoft.com/en-us/windows/win32/api/winreg/nf-winreg-initiatesystemshutdownexw)).
