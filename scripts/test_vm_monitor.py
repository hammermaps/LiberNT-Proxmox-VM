#!/usr/bin/env python3
# PROJECT:     LiberNT host tests
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Verify QEMU VM media attachments use separate AHCI ports.
# COPYRIGHT:   Copyright 2026 LiberNT contributors

import argparse
from pathlib import Path
import re
import tempfile
import unittest
from unittest.mock import patch

import vm_monitor


class QemuArgumentsTests(unittest.TestCase):
    def test_disk_and_test_payload_use_separate_ports(self):
        build_dir = Path(__file__).resolve().parent.parent / "output-Clang-amd64-debug-docker"
        args = argparse.Namespace(
            accel="kvm",
            apps=build_dir / "vpn-demo-apps.img",
            img=True,
            memory=4096,
            network_test=False,
            qemu="qemu-system-x86_64",
            smp=4,
        )

        with tempfile.TemporaryDirectory() as temporary_directory:
            code = Path(temporary_directory) / "OVMF_CODE.fd"
            variables = Path(temporary_directory) / "OVMF_VARS.fd"
            code.write_bytes(b"code")
            variables.write_bytes(b"variables")
            with patch.object(vm_monitor, "firmware_path", side_effect=(code, variables)):
                command = vm_monitor.qemu_arguments(
                    args,
                    build_dir,
                    Path(temporary_directory) / "vm-monitor.log",
                    Path(temporary_directory) / "vars-copy.fd",
                )

        devices = [command[index + 1] for index, value in enumerate(command[:-1]) if value == "-device"]
        disk = next(device for device in devices if "drive=osdisk" in device)
        payload = next(device for device in devices if "drive=apps" in device)
        disk_bus = re.search(r"bus=([^,]+)", disk).group(1)
        payload_bus = re.search(r"bus=([^,]+)", payload).group(1)
        self.assertNotEqual(disk_bus, payload_bus)


if __name__ == "__main__":
    unittest.main()
