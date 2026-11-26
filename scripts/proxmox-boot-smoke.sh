#!/bin/sh
# PROJECT:     LiberNT image tests
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Check amd64 SMP boot and VirtIO storage in QEMU
# COPYRIGHT:   Copyright 2026 Lucas <godkiller_nt@hammermaps.de>

set -eu

if [ "$#" -lt 3 ] || [ "$#" -gt 5 ]; then
    echo "Usage: $0 ISO OVMF_CODE OVMF_VARS [kvm|tcg] [block|scsi]" >&2
    exit 2
fi

iso=$(realpath -- "$1")
ovmf_code=$(realpath -- "$2")
ovmf_vars=$(realpath -- "$3")
accel=${4:-kvm}
storage=${5:-block}
for input in "$iso" "$ovmf_code" "$ovmf_vars"; do
    if [ ! -r "$input" ] || [ ! -f "$input" ]; then
        echo "Input file unavailable: $input" >&2
        exit 2
    fi
done

case "$accel" in
    kvm)
        if [ ! -r /dev/kvm ] || [ ! -w /dev/kvm ]; then
            echo "BLOCKED: /dev/kvm is unavailable. Use tcg for a software emulation check." >&2
            exit 2
        fi
        cpu=host
        ;;
    tcg) cpu=max ;;
    *) echo "Invalid QEMU accelerator: $accel" >&2; exit 2 ;;
esac

case "$storage" in
    block)
        set -- -device virtio-blk-pci,drive=smoke-disk,disable-legacy=on
        ;;
    scsi)
        set -- -object iothread,id=scsi-io \
            -device virtio-scsi-pci,id=scsi0,num_queues=1,iothread=scsi-io,disable-legacy=on \
            -device scsi-hd,bus=scsi0.0,channel=0,scsi-id=0,lun=0,drive=smoke-disk
        ;;
    *) echo "Invalid QEMU storage transport: $storage" >&2; exit 2 ;;
esac

vars=$(mktemp)
trap 'rm -f -- "$vars"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
cp -- "$ovmf_vars" "$vars"
log=${PROXMOX_BOOT_LOG:-"$(dirname -- "$iso")/proxmox-boot.log"}
: > "$log"

result=0
timeout --kill-after=2s 28s qemu-system-x86_64 \
    -machine "q35,accel=$accel" -cpu "$cpu" -smp 4 -m 4096 \
    -drive "if=pflash,format=raw,unit=0,readonly=on,file=$ovmf_code" \
    -drive "if=pflash,format=raw,unit=1,file=$vars" \
    -display none -vga std -monitor none -serial "file:$log" -no-reboot \
    -boot order=d -cdrom "$iso" \
    -blockdev driver=null-co,node-name=smoke-disk,size=34359738368,read-zeroes=on \
    "$@" \
    -netdev user,id=nic,restrict=on -device virtio-net-pci,netdev=nic \
    || result=$?

if [ "$result" -eq 137 ]; then
    echo "FAIL: QEMU did not stop after the boot test timeout. Log: $log" >&2
    exit 1
elif [ "$result" -ne 124 ]; then
    echo "FAIL: QEMU exited before the end of the boot check (status $result). Log: $log" >&2
    exit 1
fi

if ! LC_ALL=C grep -aFq 'KeStartAllProcessors: started 3 processor(s)' "$log"; then
    echo "FAIL: did not observe all four virtual CPUs starting. Log: $log" >&2
    exit 1
fi

if [ "$storage" = scsi ]; then
    if ! LC_ALL=C grep -aEq 'Disk [0-9]+ has no partition: it will be initialized as GPT for UEFI' "$log"; then
        echo "FAIL: Setup did not report the blank VirtIO SCSI disk. Log: $log" >&2
        exit 1
    fi
    echo "PASS: all four virtual CPUs started and Setup found the VirtIO SCSI disk. Log: $log"
elif ! LC_ALL=C grep -aEq 'vioblk: 67108864 blocks of 512 bytes, .*message interrupts' "$log"; then
    echo "FAIL: did not observe the 32 GiB VirtIO block disk initialized with MSI-X. Log: $log" >&2
    exit 1
else
    echo "PASS: all four virtual CPUs started and the 32 GiB VirtIO block disk initialized with MSI-X. Log: $log"
fi
