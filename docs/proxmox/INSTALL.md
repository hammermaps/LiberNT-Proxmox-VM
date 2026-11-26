# Proxmox AMD64 preview

Build the debug and release variants with the existing LiberNT toolchain and ISO target.

```sh
./configure.sh --clang --arch amd64 -DCMAKE_BUILD_TYPE=Debug -DROSCONFIG_PROFILE=proxmox-amd64-debug
CCACHE_DISABLE=1 cmake --build output-Clang-amd64-debug --target liberntiso

./configure.sh --clang --arch amd64 --release -DROSCONFIG_PROFILE=proxmox-amd64
CCACHE_DISABLE=1 cmake --build output-Clang-amd64-release --target liberntiso
```

The debug target produces `LiberNT-Proxmox-amd64-debug.iso` and the release target produces `LiberNT-Proxmox-amd64.iso`. Each build writes an ISO checksum and manifest alongside the image. Both profiles require the existing guest and fallback driver targets. The debug profile routes kernel logging to COM1.

For a short boot smoke check, use QEMU with q35, OVMF without Secure Boot, four vCPUs, 4096 MiB RAM and standard VGA. The script attaches a synthetic 32 GiB disk and a VirtIO NIC on an isolated network. The default disk is VirtIO Block and has no persistent storage.

```sh
scripts/proxmox-boot-smoke.sh output-Clang-amd64-debug/LiberNT-Proxmox-amd64-debug.iso \
  /usr/share/OVMF/OVMF_CODE_4M.fd /usr/share/OVMF/OVMF_VARS_4M.fd tcg
```

Use `kvm` in place of `tcg` on a host with access to `/dev/kvm`. Set `PROXMOX_BOOT_LOG` to an alternate working log if another VM has the default log open. This helper has a 28-second wall-clock limit; the Proxmox ISO may need a longer direct QMP run to finish EFI loading. See [the test report](TEST_REPORT.md) for the current validation.

Append `scsi` after the accelerator to attach the blank disk through a single-queue VirtIO SCSI controller. The current Proxmox Release ISO includes the boot-start `vioscsi` miniport. Setup enumeration, installation, two boots, and repeated guest file write/read comparisons passed in QEMU TCG. RDP, Guest Agent support, and dedicated Proxmox validation remain pending.
