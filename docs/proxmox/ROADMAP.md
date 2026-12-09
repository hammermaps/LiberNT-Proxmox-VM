# Proxmox integration roadmap

Base revision: `2ff5d16d56ecf3df152f9ca308729ca3170f52ac` (`master`, 2026-12-02).
Work branch: `feature/proxmox-guest-integration`.

## Milestone 0: repository and build inventory

Status: source inventory and generic QEMU boot verified.

- The amd64 ISO targets build with the local compiler-runtime assembly target fix. This is not an unmodified reference build.
- The Proxmox profiles package `vioblk`, `vioscsi`, and `netkvm`; only the Proxmox system hive registers `vioscsi` as boot start.
- `base/services/rdpserver` is an optional FreeRDP-based console mirror, not a Terminal Services implementation, and is disabled by its in-tree configuration.
- No QEMU Guest Agent or VirtIO serial guest transport implementation was found in the source inventory.

## Milestone 1: guest boot and storage/network baseline

Status: storage install passes in QEMU TCG. The installed system passes boot, bounded I/O, and DHCP checks in QEMU KVM. DNS resolution and TCP transfer remain unverified.

- Proxmox Debug and Release amd64 ISOs build with Clang 24.0.0. The Release artifact contains `vioscsi.sys` and `vioscsi.inf`; current hashes are in `TEST_REPORT.md`.
- The current Release ISO reached the live desktop in QEMU TCG. Setup enumerated a modern 32 GiB VirtIO SCSI disk as SAS/GPT.
- The current Release artifact installed and booted twice from VirtIO SCSI. A 4.4 MB file passed repeated guest write/copy/byte-compare checks and remained identical after a warm reboot; QEMU reported no failed I/O or flush operations.
- The amd64 interrupt dispatcher now issues APIC EOI before restoring CR8. The installed VirtIO SCSI system reached the desktop and passed a guest copy and byte comparison in QEMU KVM.
- The installed system bound the VirtIO NIC and received an IPv4 lease from isolated QEMU user networking. Its DNS query timed out with QEMU networking restricted; TCP transfer was not run.
- The latest Release ISO with the Storport dump-path changes reached the desktop under QEMU KVM with the existing VirtIO SCSI test disk attached. The disk passes `qemu-img check`; this was not a crash-dump test.
- Test a fresh installation under KVM and on a dedicated Proxmox VM. Verify DNS and sustained TCP transfer on an isolated test network. Exercise crash-dump write/readback. Retain the SATA/AHCI and E1000 fallback paths.

## Milestone 2: QEMU Guest Agent

Status: The amd64 Proxmox Debug ISO builds and stages the service and VirtIO Serial driver. On the installed VirtIO-SCSI test guest, QGA sync, ping, agent info, IP query and a real reboot/reset followed by a second successful QGA ping pass under QEMU 6.2 KVM. The shutdown implementation now uses `InitiateSystemShutdownExW`; `halt`/`powerdown`, Windows 11 parity, generic-image exclusion and dedicated Proxmox checks remain open.

The component boundary and RPC allowlist are documented in [GUEST-AGENT-ARCHITECTURE.md](GUEST-AGENT-ARCHITECTURE.md). The Proxmox image includes `vioserial.sys` and its INF, and the system hive registers the driver. QEMU announced `org.qemu.guest_agent.0`; after installation the service answered delimited synchronization, ping, agent info and IP enumeration. A QGA reboot request produced a guest RESET event, then the service restarted and answered a fresh sync and ping. See [TEST_REPORT.md](TEST_REPORT.md) for the ISO hash and exact VM configuration.

- Build the Proxmox Debug and Release images and confirm the service is absent from generic images.
- Test bidirectional byte-stream I/O on `org.qemu.guest_agent.0` with a guest client. Sync and command/response bytes pass; reconnect/reset and teardown are still open.
- Test ping, IP query, shutdown and reboot through QEMU Guest Agent/QMP with explicit rejection of unsupported RPCs. Ping, IP query, unsupported RPC rejection and reboot pass; test `halt` and `powerdown` separately.
- Keep freeze/thaw unavailable until backup consistency has been demonstrated.

## Milestone 3: remote desktop

Status: blocked on a native remote-session service.

- The existing console mirror is not sufficient for a native service, authentication/session isolation, or NLA requirements.
- Establish an NT session and security architecture before choosing or importing a protocol implementation.
- Test TLS, authentication failures, input, graphics and reconnect before enabling any listener by default.

## Milestone 4: release artifacts

Status: amd64 Proxmox artifacts built and locally verified.

- Both local ISOs have SHA-256 files, build manifests and build logs.
- Verify independent rebuilds with the pinned toolchain and dependencies. Complete license notices before publishing the artifacts.
- Complete dedicated Proxmox testing, VirtIO storage/network stress, I/O integrity and RDP/Guest Agent work before marking an ISO ready.

## Additional TODOs

- Test Siedle BPS from `BPS_650-0_V2_18_0_2_Build_4533` and both PRI USB driver packages, `Siedle_PRI_602_USB_Driver_*` and `Siedle_PRI-USB_Driver_*`, on LiberNT. Verify installation, device binding and application operation with a USB-passthrough test setup; the test setup can be provided.
- Add optional compression for RAM/swap backing files, enabled for low-memory systems, and evaluate a modern compression algorithm against memory use and performance.
