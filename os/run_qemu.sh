#!/usr/bin/env bash
# Starts LogOS in QEMU.  os/run_qemu.sh [gui|serial] ; KERNEL=path (default os/out/vmlinuz) ; APPEND="extra kernel args"
set -euo pipefail
cd "$(dirname "$0")/.."
KERNEL=${KERNEL:-os/out/vmlinuz}; INITRD=${INITRD:-os/out/logos-initramfs.gz}; MODE=${1:-gui}
[ -f "$KERNEL" ] || { echo "kernel not found: $KERNEL (see os/README_LOGOS.md: os/kernel/build_kernel.sh)"; exit 1; }
ARGS=(-m 512 -kernel "$KERNEL" -initrd "$INITRD" -netdev user,id=n0 -device virtio-net-pci,netdev=n0)
[ -w /dev/kvm ] && ARGS+=(-enable-kvm -cpu host)
if [ "$MODE" = serial ]; then
  exec qemu-system-x86_64 "${ARGS[@]}" -nographic -append "console=ttyS0 panic=-1 ${APPEND:-}"
else
  exec qemu-system-x86_64 "${ARGS[@]}" -vga std -serial stdio -append "console=tty0 console=ttyS0 panic=-1 ${APPEND:-}"
fi
