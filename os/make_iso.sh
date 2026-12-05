#!/usr/bin/env bash
# Makes a bootable ISO (BIOS + UEFI) with GRUB: os/out/logos.iso. Needs grub-mkrescue (grub-pc-bin, grub-efi-amd64-bin, xorriso, mtools).
set -euo pipefail
cd "$(dirname "$0")/.."
KERNEL=${KERNEL:-os/out/vmlinuz}; INITRD=${INITRD:-os/out/logos-initramfs.gz}; I=os/out/iso
rm -rf "$I"; mkdir -p "$I/boot/grub"; cp "$KERNEL" "$I/boot/vmlinuz"; cp "$INITRD" "$I/boot/initramfs.gz"
cat > "$I/boot/grub/grub.cfg" <<'G'
set timeout=2
set default=0
menuentry "LogOS" {
  linux /boot/vmlinuz console=tty0 quiet logl.exit=reboot
  initrd /boot/initramfs.gz
}
menuentry "LogOS (recovery console)" {
  linux /boot/vmlinuz console=tty0 logl.exit=repl
  initrd /boot/initramfs.gz
}
G
grub-mkrescue -o os/out/logos.iso "$I"
echo "== os/out/logos.iso: use it in a VM (VirtualBox, VMware, QEMU) or write it to a USB stick (dd) to boot a real PC"
