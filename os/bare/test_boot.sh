#!/bin/sh
# Boots a --bare program under QEMU and checks the serial output.   usage: os/bare/test_boot.sh ./logl [program.log-] [expected-text...]
# Needs: gcc, binutils, qemu-system-x86_64.   The program must end with Stop (ACPI power-off) so QEMU exits by itself.
set -e
LOGL=${1:?usage: test_boot.sh ./logl [program.log-]}
PROG=${2:-os/bare/examples/boot_test.log-}
OUT=$(mktemp -d)
echo "[test_boot v3 - con marcadores de arranque]"
"$LOGL" --bare "$PROG" --build -o "$OUT/os" >"$OUT/build.log" 2>&1 || { cat "$OUT/build.log"; exit 1; }
timeout 60 qemu-system-x86_64 -kernel "$OUT/os/kernel32.elf" -m 128 -display none -no-reboot -d int,cpu_reset,guest_errors -D "$OUT/qemu.log" -serial "file:$OUT/serial.log" >"$OUT/qemu.out" 2>&1 || true
echo "--- qemu stdout/stderr:"; cat "$OUT/qemu.out"
echo "--- qemu log (CPU state at reset / exceptions):"; grep -E "^(check_exception|CPU Reset|RIP=|RAX=|CR0=|CR2=|EFER=|ES =|CS =|[ ]*[0-9]+: v=)" "$OUT/qemu.log" 2>/dev/null | tail -30 || true
echo "--- serial:"; cat "$OUT/serial.log" 2>/dev/null || true
ok=1
for want in "BARE-BOOT-START" "cpu vendor ok" "sum=5050" "b3=44" "mem ok" "timer ok" "BARE-BOOT-OK" "[stop]"; do
  grep -qF "$want" "$OUT/serial.log" || { echo "MISSING: $want"; ok=0; }
done
[ "$ok" = 1 ] && echo "BOOT TEST PASSED" || { echo "BOOT TEST FAILED"; exit 1; }
