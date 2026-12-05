#!/usr/bin/env bash
# Downloads and builds a small x86_64 Linux kernel for LogOS -> os/out/vmlinuz  (needs gcc, make, bc, flex, bison, libssl-dev, libelf-dev)
set -euo pipefail
cd "$(dirname "$0")/../.."
V=${KERNEL_VERSION:-6.12.20}; D=os/out/kernel-src
mkdir -p os/out; [ -d "$D" ] || { curl -fsSL "https://cdn.kernel.org/pub/linux/kernel/v${V%%.*}.x/linux-$V.tar.xz" | tar -xJ -C os/out; mv "os/out/linux-$V" "$D"; }
cd "$D"; make defconfig >/dev/null; ./scripts/kconfig/merge_config.sh -m .config ../../kernel/logos.config >/dev/null; make olddefconfig >/dev/null
make -j"$(nproc)" bzImage; cp arch/x86/boot/bzImage ../vmlinuz; echo "== os/out/vmlinuz"
