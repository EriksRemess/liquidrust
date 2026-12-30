#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Run from module/ with a built x86_64 kernel and CONFIG_UHID=m.
set -euo pipefail

kernel=$(realpath "$1")
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT

mkdir -p "$tmp/root"/{dev,sys} "$tmp/src"
install -m 0644 Makefile liquidrust_hid.c liquidrust_protocol.h "$tmp/src/"
make -C "$tmp/src" KDIR="$kernel"
install -m 0644 "$kernel/drivers/hid/uhid.ko" "$tmp/src/liquidrust_hid.ko" "$tmp/root/"
cc -static -pthread -O2 -Wall -Wextra -Werror tests/guest.c -o "$tmp/root/init"

(
    cd "$tmp/root"
    find . -print0 | cpio --quiet --null -o -H newc -O "$tmp/initrd"
)

# No host disks, USB passthrough or network. A panic or failed assertion
# can also shut down the guest with QEMU exit code zero, so check the log.
timeout 45s qemu-system-x86_64 -accel tcg -cpu max,vendor=AuthenticAMD \
    -smp 2 -m 512 -nic none -no-reboot -nodefaults -display none -serial stdio \
    -kernel "$kernel/arch/x86/boot/bzImage" -initrd "$tmp/initrd" \
    -append "console=ttyS0,115200 panic=-1 panic_on_warn=1 quiet" | tee "$tmp/log"
grep -q '^liquidrust VM tests passed' "$tmp/log"
