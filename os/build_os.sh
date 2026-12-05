#!/usr/bin/env bash
# Builds the LogOS root filesystem (and an initramfs) with the Log interpreter as /init.
#   os/build_os.sh                 -> os/out/rootfs, os/out/logos-initramfs.gz
#   CC=musl-gcc os/build_os.sh     (a static musl build is smaller; plain gcc -static works too)
#   BUSYBOX=/path/busybox          (a static busybox gives the terminal real commands: ls, cat, ...)
set -euo pipefail
cd "$(dirname "$0")/.."
OUT=os/out; ROOT=$OUT/rootfs
CC=${CC:-}
if [ -z "$CC" ]; then if command -v musl-gcc >/dev/null 2>&1; then CC=musl-gcc; else CC=gcc; fi; fi
mkdir -p "$OUT"
echo "== compiling logl (static) with $CC"
$CC -O2 -static -o "$OUT/logl" logl.c -lm -lpthread
rm -rf "$ROOT"
mkdir -p "$ROOT"/{proc,sys,dev,tmp,run,etc,root,mnt,data,bin,sbin,apps}
cp "$OUT/logl" "$ROOT/init"
cp os/rootfs/init.log+ os/rootfs/tests_boot.log+ "$ROOT/"
cp os/rootfs/apps/* "$ROOT/apps/"
BB=${BUSYBOX:-$(command -v busybox || true)}
if [ -n "$BB" ] && ! ldd "$BB" 2>&1 | grep -q "not a dynamic"; then echo "== warning: $BB is not static; skipping busybox (install busybox-static)"; BB=""; fi
if [ -n "$BB" ]; then
  echo "== busybox: $BB"; cp "$BB" "$ROOT/bin/busybox"; chmod +x "$ROOT/bin/busybox"
  for a in $("$ROOT/bin/busybox" --list); do ln -sf busybox "$ROOT/bin/$a" 2>/dev/null || true; done
else
  echo "== no static busybox: the terminal will have no external commands (only Log)"
fi
echo "root:x:0:0:root:/root:/bin/sh" > "$ROOT/etc/passwd"; echo "root:x:0:" > "$ROOT/etc/group"
echo "logos" > "$ROOT/etc/hostname"
if [ "${BUILD_ONLY_ROOTFS:-0}" != 1 ]; then
  command -v cpio >/dev/null || { echo "cpio is needed to pack the initramfs (apt install cpio)"; exit 1; }
  ( cd "$ROOT" && find . -print0 | cpio --null -o --format=newc --quiet ) | gzip -9 > "$OUT/logos-initramfs.gz"
  echo "== $OUT/logos-initramfs.gz ($(du -h "$OUT/logos-initramfs.gz" | cut -f1))"
fi
