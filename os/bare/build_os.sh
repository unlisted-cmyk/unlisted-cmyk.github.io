#!/bin/sh
# Builds the Log OS: a bootable x86-64 kernel that runs the REAL interpreter (logl.c) with windows, an editor and games.
#   sh os/bare/build_os.sh [out_dir]      ->  out_dir/logos-kernel.elf (GRUB), logos-kernel32.elf (qemu -kernel), logos.iso (if grub-mkrescue is installed)
# Needs: gcc (x86-64), binutils, tar.  Optional: grub-mkrescue + xorriso for the ISO.
set -e
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd); OUT=${1:-$ROOT/os/out-bare}
CC=${CC:-gcc}
mkdir -p "$OUT"; W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
CF="-std=gnu11 -O2 -w -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie -fno-common -mno-red-zone -march=x86-64 -mtune=generic -mno-avx -mno-avx2 -mno-bmi -mno-bmi2 -mno-fma -mno-popcnt -fcf-protection=none -fno-asynchronous-unwind-tables -fno-tree-loop-distribute-patterns"
echo "== interpreter (logl.c, the same file as the other binaries)"
$CC $CF -Dmain=logl_bare_main -DLOGL_BARE -c "$ROOT/logl.c" -o "$W/logl.o"
objcopy --rename-section .data=.logl_data --rename-section .bss=.logl_bss "$W/logl.o"
echo "== libk (C library) + kernel"
for f in lk_core lk_math lk_printf lk_fs lk_store lk_thread; do $CC $CF -I"$HERE/libk" -c "$HERE/libk/$f.c" -o "$W/$f.o"; done
$CC $CF -DOS_MODE -I"$HERE" -I"$HERE/libk" -c "$HERE/rt_kernel.c" -o "$W/rt_kernel.o"
$CC $CF -c "$HERE/boot.S" -o "$W/boot.o"
for r in 640x480 800x600 1024x768; do $CC $CF -Wa,--defsym,MB_VIDEO=1 -Wa,--defsym,MB_W=${r%x*} -Wa,--defsym,MB_H=${r#*x} -c "$HERE/boot.S" -o "$W/boot_$r.o"; done
echo "== initfs (programs, games, docs)"
mkdir -p "$W/fs/apps" "$W/fs/games" "$W/fs/run" "$W/fs/docs"
cp "$HERE"/osfs/apps/* "$W/fs/apps/"; cp "$HERE"/osfs/games/* "$W/fs/games/"
[ -d "$ROOT/docs" ] && cp "$ROOT"/docs/* "$W/fs/docs/" 2>/dev/null || true
echo 0 > "$W/fs/run/next"; : > "$W/fs/run/next"
( cd "$W/fs" && tar --format=ustar --owner=0 --group=0 -cf "$W/initfs.tar" . )
printf '.section .initfs, "a"\n.incbin "%s"\n' "$W/initfs.tar" > "$W/initfs.S"; $CC $CF -c "$W/initfs.S" -o "$W/initfs.o"
OBJS="$W/rt_kernel.o $W/logl.o $W/lk_core.o $W/lk_math.o $W/lk_printf.o $W/lk_fs.o $W/lk_store.o $W/lk_thread.o $W/initfs.o"
if objdump -d $OBJS 2>/dev/null | grep -qE '[[:space:]]v[a-z0-9]+[[:space:]].*%[xyz]mm'; then echo "ERROR: el compilador genero instrucciones AVX (VEX)"; exit 1; fi
LD="$CC -nostdlib -static -no-pie -T $HERE/os.ld -Wl,-z,max-page-size=4096 -Wl,-z,noexecstack"
$LD -o "$W/k32.elf" "$W/boot.o" $OBJS -lgcc
for r in 640x480 800x600 1024x768; do $LD -o "$W/k$r.elf" "$W/boot_$r.o" $OBJS -lgcc; done
cp "$W/k1024x768.elf" "$OUT/logos-kernel.elf"
objcopy -O elf32-i386 "$W/k32.elf" "$OUT/logos-kernel32.elf"
echo "built: $OUT/logos-kernel.elf $OUT/logos-kernel32.elf"
if command -v grub-mkrescue >/dev/null 2>&1; then
  rm -rf "$W/iso"; mkdir -p "$W/iso/boot/grub"; cp "$W/k640x480.elf" "$W/iso/boot/k640.elf"; cp "$W/k800x600.elf" "$W/iso/boot/k800.elf"; cp "$W/k1024x768.elf" "$W/iso/boot/k1024.elf"; cp "$OUT/logos-kernel32.elf" "$W/iso/boot/ksafe.elf"
  cat > "$W/iso/boot/grub/grub.cfg" <<'GRUBCFG'
set timeout=6
set default=1
menuentry "Log OS 640x480 (mas fluido)" {
  multiboot /boot/k640.elf
  boot
}
menuentry "Log OS 800x600 (recomendado)" {
  multiboot /boot/k800.elf
  boot
}
menuentry "Log OS 1024x768 (mas nitido)" {
  multiboot /boot/k1024.elf
  boot
}
menuentry "Log OS modo seguro (sin pedir resolucion a GRUB)" {
  multiboot /boot/ksafe.elf
  boot
}
GRUBCFG
  grub-mkrescue -o "$OUT/logos.iso" "$W/iso" >/dev/null 2>&1 && echo "built: $OUT/logos.iso" || echo "grub-mkrescue failed (no ISO)"
fi
