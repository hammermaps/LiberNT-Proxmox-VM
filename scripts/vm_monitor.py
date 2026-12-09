#!/usr/bin/env python3
"""Boot an existing LiberNT ISO or disk image in a monitored QEMU VM."""

import argparse
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time


SCRIPT_DIR = Path(__file__).resolve().parent
REPO_DIR = SCRIPT_DIR.parent
DEFAULT_BUILD_DIR = REPO_DIR / "output-Clang-amd64-debug-docker"
SUCCESS_PATTERN = re.compile(rb"KeStartAllProcessors: started (\d+) processor\(s\)")
FAILURE_MARKERS = (b"*** Fatal System Error:", b"*** Assertion failed:")


def build_directory():
    configured = os.environ.get("REACTOS_BUILD_DIR")
    if configured:
        return Path(configured).expanduser().resolve()
    if (Path.cwd() / "build.ninja").is_file():
        return Path.cwd().resolve()
    return DEFAULT_BUILD_DIR.resolve()


def firmware_path(variable, candidates):
    selected = os.environ.get(variable)
    if selected:
        path = Path(selected).expanduser().resolve()
        if path.is_file():
            return path
        raise RuntimeError(f"{variable} does not name a file: {path}")
    for candidate in candidates:
        path = Path(candidate)
        if path.is_file():
            return path
    raise RuntimeError(f"UEFI firmware not found; set {variable}")


def parse_arguments():
    build_dir = build_directory()
    parser = argparse.ArgumentParser(description=__doc__)
    media = parser.add_mutually_exclusive_group()
    media.add_argument("--iso", nargs="?", const=str(build_dir / "LiberNT.iso"))
    media.add_argument("--img", action="store_true")
    parser.add_argument("--apps", type=Path, help="existing raw application payload image")
    parser.add_argument("--network-test", action="store_true", help="allow guest networking for an isolated test server")
    parser.add_argument("--smp", type=int, default=4)
    parser.add_argument("--timeout", type=int, default=30)
    parser.add_argument("--stall", type=int, default=6)
    parser.add_argument("--memory", type=int, default=4096, metavar="MIB")
    parser.add_argument("--accel", choices=("kvm", "tcg"), default="kvm")
    parser.add_argument("--qemu", default=os.environ.get("ROS_QEMU_X86_64", "qemu-system-x86_64"))
    args = parser.parse_args()
    if not 1 <= args.smp <= 64:
        parser.error("--smp must be between 1 and 64")
    if args.timeout < 1:
        parser.error("--timeout must be at least 1 second")
    if not 1 <= args.stall <= 6:
        parser.error("--stall must be between 1 and 6 seconds")
    if args.memory < 512:
        parser.error("--memory must be at least 512 MiB")
    return args, build_dir


def qemu_arguments(args, build_dir, log_path, vars_path):
    code = firmware_path("OVMF_CODE", ("/usr/share/OVMF/OVMF_CODE_4M.fd", "/usr/share/OVMF/OVMF_CODE.fd"))
    vars_template = firmware_path("OVMF_VARS", ("/usr/share/OVMF/OVMF_VARS_4M.fd", "/usr/share/OVMF/OVMF_VARS.fd"))
    shutil.copyfile(vars_template, vars_path)
    command = [
        args.qemu,
        "-machine", f"q35,accel={args.accel}",
        "-cpu", "host" if args.accel == "kvm" else "max",
        "-smp", str(args.smp),
        "-m", str(args.memory),
        "-drive", f"if=pflash,format=raw,unit=0,readonly=on,file={code}",
        "-drive", f"if=pflash,format=raw,unit=1,file={vars_path}",
        "-display", "none",
        "-vga", "std",
        "-monitor", "none",
        "-serial", f"file:{log_path}",
        "-no-reboot",
        "-netdev", "user,id=net0" if args.network_test else "user,id=net0,restrict=on",
        "-device", "e1000,netdev=net0",
    ]
    if args.img:
        boot_image = build_dir / "LiberNT.img"
        if not boot_image.is_file():
            raise RuntimeError(f"existing disk image not found: {boot_image}; build it with ninja -C {build_dir} liberntimg")
        command.extend(("-drive", f"if=none,id=osdisk,format=raw,file={boot_image},file.locking=off", "-device", "ide-hd,drive=osdisk,bus=ide.1", "-boot", "order=c"))
    else:
        iso_path = Path(args.iso or (build_dir / "LiberNT.iso")).expanduser().resolve()
        if not iso_path.is_file():
            raise RuntimeError(f"ISO not found: {iso_path}")
        command.extend(("-drive", f"file={iso_path},media=cdrom,readonly=on", "-boot", "order=d"))
    if args.apps:
        payload = args.apps.expanduser().resolve()
        if not payload.is_file():
            raise RuntimeError(f"--apps requires an existing raw image file: {payload}")
        apps_bus = "ide.2" if args.img else "ide.1"
        command.extend(("-smbios", "type=11,value=libernt.applaunch", "-drive", f"if=none,id=apps,format=raw,media=cdrom,readonly=on,file={payload},file.locking=off", "-device", f"ide-cd,drive=apps,bus={apps_bus}"))
    return command


def monitor_vm(process, log_path, timeout_seconds, stall_seconds, expected_cpus, completion_marker):
    start = time.monotonic()
    last_change = start
    last_size = 0
    success_seen = False
    result = "FAIL"
    reason = "kernel did not report processor startup"
    while True:
        now = time.monotonic()
        try:
            data = log_path.read_bytes()
        except OSError:
            data = b""
        if len(data) != last_size:
            last_size = len(data)
            last_change = now
        if any(marker in data for marker in FAILURE_MARKERS):
            reason = "kernel log contains a fatal error or assertion"
            break
        match = SUCCESS_PATTERN.search(data)
        if match and int(match.group(1)) >= expected_cpus:
            success_seen = True
        if completion_marker and completion_marker in data:
            result = "PASS"
            reason = f"application launcher reported completion: {completion_marker}"
            break
        if process.poll() is not None:
            reason = f"QEMU exited early with status {process.returncode}"
            if success_seen and not completion_marker:
                result = "PASS"
                reason = f"kernel started {expected_cpus} or more processors before QEMU exited"
            break
        elapsed = now - start
        if success_seen and not completion_marker and now - last_change >= stall_seconds:
            result = "PASS"
            reason = f"kernel started {expected_cpus} or more processors; serial output then became idle"
            break
        if last_size and not success_seen and now - last_change >= stall_seconds:
            reason = f"serial output stalled for {stall_seconds} seconds before processor startup"
            break
        if elapsed >= timeout_seconds:
            if success_seen and not completion_marker:
                result = "PASS"
                reason = f"kernel started {expected_cpus} or more processors within {timeout_seconds} seconds"
            elif success_seen and completion_marker:
                reason = f"timed out after {timeout_seconds} seconds waiting for {completion_marker}"
            else:
                reason = f"timed out after {timeout_seconds} seconds before processor startup"
            break
        time.sleep(0.25)
    return result, reason


def main():
    args, build_dir = parse_arguments()
    qemu = shutil.which(args.qemu)
    if qemu is None:
        print(f"QEMU binary not found: {args.qemu}", file=sys.stderr)
        return 2
    if args.accel == "kvm" and not (os.access("/dev/kvm", os.R_OK) and os.access("/dev/kvm", os.W_OK)):
        print("KVM is unavailable to this user; use --accel tcg for software emulation.", file=sys.stderr)
        return 2
    build_dir.mkdir(parents=True, exist_ok=True)
    log_path = build_dir / "vm-monitor.log"
    expected_cpus = max(args.smp - 1, 0)
    try:
        with tempfile.TemporaryDirectory(prefix="libernt-vm-") as temporary_dir:
            vars_path = Path(temporary_dir) / "OVMF_VARS.fd"
            command = qemu_arguments(args, build_dir, log_path, vars_path)
            log_path.write_bytes(b"")
            print(f"QEMU: {qemu}")
            print(f"Build tree: {build_dir}")
            print(f"Serial log: {log_path}")
            print(f"Timeout/stall: {args.timeout}s/{args.stall}s")
            process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
            try:
                result, reason = monitor_vm(process, log_path, args.timeout, args.stall, expected_cpus,
                                            b"APPLAUNCH_EXIT" if args.apps else None)
            except KeyboardInterrupt:
                process.send_signal(signal.SIGINT)
                process.wait(timeout=5)
                return 130
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
            print(f"{result}: {reason}. Log: {log_path}")
            return 0 if result == "PASS" else 1
    except (OSError, RuntimeError) as error:
        print(str(error), file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
