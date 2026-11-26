# AGENTS – LiberNT Proxmox Edition

## Auftrag
Erstelle aus https://github.com/LiberNT/LiberNT eine reproduzierbare amd64-Installations-ISO mit nativem RDP-Server, integrierten VirtIO-Treibern und QEMU Guest Agent. Physische Hardwaretreiber dürfen über ein separates Profil ausgeschlossen, aber nicht gelöscht werden. Bestehende AGENTS.md hat Vorrang bei projektspezifischen Vorgaben. Ermittle den aktuellen Entwicklungsbranch und dokumentiere den Basiscommit. Arbeitsbranch: `feature/proxmox-guest-integration`.

## Vorgehen
1. Inventar: Buildsystem, Installer, Bootloader, Kernel, HAL, PnP, StorPort, NDIS, WDF, Grafik, Winlogon, Dienste und bestehende Treiber untersuchen. Unveränderten Referenzbuild und QEMU-Boot nachweisen. Vorhandene Komponenten bevorzugen. Kompatibilitätslücken als konkrete Befunde dokumentieren.
2. Profile: generic-amd64 unverändert lassen; proxmox-amd64, proxmox-amd64-debug und optional proxmox-amd64-minimal in bestehendes Konfigurationssystem integrieren. Namen sind Vorschläge, keine vorhandenen Optionen. Keine physischen Treiber löschen. WLAN, Bluetooth, Hersteller-GPU, Laptop-, physische Audio- und RAID-Treiber optional ausschließen. ACPI, SMP, PCIe, USB/HID, Standard-VGA, SATA/AHCI und E1000 als Fallback erhalten.
3. VirtIO: PCI-Transport, SCSI, Block, NetKVM zuerst; Serial und RNG danach; Balloon, GPU, Input und FS optional. Upstream virtio-win als Referenz, Lizenz/ABI prüfen. DMA, MSI-X, Virtqueues, Reset, Flush und Discard testen. Bootkritische Treiber in Setup und installiertem System registrieren. Keine zusätzliche Treiber-ISO erforderlich. Keine Binärkompatibilität unterstellen.
4. RDP: nativer Systemdienst, TCP 3389, TLS, echte Benutzeranmeldung, Desktopübertragung und Eingabe; zunächst eine interaktive Sitzung, danach Reconnect, dynamische Auflösung, Clipboard, NLA, unabhängige Sitzungen, Audio und Laufwerksumleitung. FreeRDP, xrdp und Microsoft Open Specifications als Referenzen; Lizenz prüfen. Keine lokale Daueranmeldung oder physische GPU voraussetzen. RDP bei Setup explizit aktivierbar, eindeutige TLS-Zertifikate, keine Standardpasswörter, Firewall, Rate-Limits, Logs, kein unsicherer Fallback. Fehlende NLA transparent dokumentieren; ungetestete Funktionen nicht freigeben.
5. QEMU Guest Agent: VirtIO Serial org.qemu.guest_agent.0; ping, IP-Abfrage, Shutdown, Reboot zuerst, dann OS-Infos und Zeit. Freeze/Thaw erst nach nachgewiesener Backup-Konsistenz freigeben; unbekannte RPCs mit Fehler quittieren. Hostseitig nicht benötigte privilegierte RPCs sperren. RDP und Agent unabhängig.
6. Optimierung: KVM-CPUID, stabile Zeitquelle, SMP, Idle/Halt, Interrupts, Multiqueue, RAM und I/O messen. Kein pauschales Abschalten von Sicherheitsmechanismen. Balloon erst nach Speicherdrucktests aktivieren. Live-Migration nur mit kompatiblem CPU-Modell testen.
7. Build: vorhandenen ISO-Target erweitern; Debug- und Release-ISO, SHA256, Manifest, Commit-ID, Lizenzhinweise, Buildlogs. Reproduzierbare Toolchain und Abhängigkeiten pinnen. Offlineinstallation testen. Keine bestehende Release-Pipeline überschreiben.

## Proxmox-Referenzprofil
AMD64, q35, OVMF ohne Secure Boot bis zur Verifikation, 4 vCPU, 4096 MiB RAM fest, 32 GiB VirtIO SCSI single mit iothread, VirtIO NIC, Standard-VGA, Guest Agent nach dessen Implementierung. CPU host für Einzelhost, gemeinsames CPU-Modell bei Migration. SeaBIOS/SATA/E1000 als diagnostischer Fallback soweit vom Projekt unterstützt. Keine physische GPU. Keine produktiven VM-IDs oder Datenträger überschreiben.

## Abnahme und Tests
- Referenzbuild und generisches Profil bleiben funktionsfähig.
- ISO bootet; Setup erkennt VirtIO-SCSI, installiert und startet ohne Zusatz-ISO.
- VirtIO-Netzwerk mit DHCP, DNS, TCP und stabiler Datenübertragung.
- RDP mit Windows mstsc und Remmina: TLS, gültige/ungültige Anmeldung, Grafik, Eingabe, Trennung, Wiederverbindung; keine unautorisierte Sitzung.
- Guest Agent: ping, IP, Shutdown und Reboot via Proxmox.
- Mehrfacher Neustart, I/O-Integrität, SMP, Ressourcenverbrauch, Backup/Restore; Freeze nur nach bestandenem Test.
- QEMU/KVM automatisierte Smoke-Tests; Proxmox-Integration auf dedizierter Test-VM; fehlende Testumgebung als BLOCKED melden.
- Debug- und Release-Builds, keine falschen Erfolgsmeldungen. Testprotokoll mit Commit, VM-Konfiguration, Logs und PASS/FAIL/BLOCKED.

## Lieferumfang
`LiberNT-Proxmox-amd64.iso`, Debug-ISO, SHA256, Buildmanifest, `docs/proxmox/INSTALL.md`, `DRIVER-COMPATIBILITY.md`, `RDP-ARCHITECTURE.md`, `TEST-REPORT.md`, `ROADMAP.md`, CI-Skripte und optional VM-Erstellungsskript mit expliziten Parametern. Pfade an vorhandene Struktur anpassen. Kleine überprüfbare Commits, ROADMAP nach jedem Meilenstein aktualisieren. Keine ungeprüften Änderungen an Main; Push/PR nur bei vorhandener Berechtigung.

## Referenzen
- https://github.com/LiberNT/LiberNT
- https://github.com/virtio-win/kvm-guest-drivers-windows
- https://github.com/FreeRDP/FreeRDP
- https://github.com/neutrinolabs/xrdp
- https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-rdpbcgr/
- https://pve.proxmox.com/wiki/Windows_VirtIO_Drivers
- https://www.qemu.org/docs/master/interop/qemu-ga-ref.html

## Einschränkungen
Dies ist eine Arbeitsanweisung, kein Nachweis vorhandener Treiber oder eines funktionierenden RDP-Servers. Konkrete Quellcodepfade und Kompatibilität sind im ersten Meilenstein zu verifizieren.
