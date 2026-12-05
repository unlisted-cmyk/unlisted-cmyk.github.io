#!/bin/sh
# Boots a --bare program under QEMU and checks the serial output.   usage: os/bare/test_boot.sh ./logl [program.log-] [expected-text...]
# Needs: gcc, binutils, qemu-system-x86_64.   The program must end with Stop (ACPI power-off) so QEMU exits by itself.
set -e
LOGL=${1:?usage: test_boot.sh ./logl [program.log-]}
PROG=${2:-os/bare/examples/boot_test.log-}
OUT=$(mktemp -d)
echo "[test_boot v3 - v6 diagnostico]"
"$LOGL" --bare "$PROG" --build -o "$OUT/os" >"$OUT/build.log" 2>&1 || { cat "$OUT/build.log"; exit 1; }
run_qemu(){   # $1 = cpu model
  timeout 60 qemu-system-x86_64 -cpu "$1" -kernel "$OUT/os/kernel32.elf" -m 128 -display none -no-reboot -d int,cpu_reset,guest_errors -D "$OUT/qemu.log" -serial "file:$OUT/serial.log" >"$OUT/qemu.out" 2>&1 || true
}
run_qemu qemu64
qemu-system-x86_64 --version | head -1
echo "--- qemu stdout/stderr:"; cat "$OUT/qemu.out"
echo "--- qemu log, PRIMERAS excepciones (cpu qemu64):"; grep -E "^(check_exception|[ ]*[0-9]+: v=)" "$OUT/qemu.log" 2>/dev/null | head -12 || true
echo "--- qemu log, ULTIMO estado:"; grep -E "^(CPU Reset|RIP=|CR0=|EFER=)" "$OUT/qemu.log" 2>/dev/null | tail -4 || true
echo "--- serial (cpu qemu64):"; head -c 3000 "$OUT/serial.log" 2>/dev/null || true
echo
if ! grep -qF "BARE-BOOT-OK" "$OUT/serial.log" 2>/dev/null; then
  cp "$OUT/serial.log" "$OUT/serial_qemu64.log" 2>/dev/null || true
  run_qemu max
  echo "--- serial (cpu max):"; head -c 1500 "$OUT/serial.log" 2>/dev/null || true
  echo
  if grep -qF "BARE-BOOT-OK" "$OUT/serial.log" 2>/dev/null; then echo "NOTA: funciona con -cpu max pero NO con qemu64"; fi
  [ -s "$OUT/serial_qemu64.log" ] && cp "$OUT/serial_qemu64.log" "$OUT/serial.log.q64"
  run_qemu qemu64   # restore: judge on qemu64
fi
ok=1
for want in "BARE-BOOT-START" "cpu vendor ok" "sum=5050" "b3=44" "mem ok" "timer ok" "BARE-BOOT-OK" "[stop]"; do
  grep -qF "$want" "$OUT/serial.log" || { echo "MISSING: $want"; ok=0; }
done
[ "$ok" = 1 ] && echo "BOOT TEST PASSED" || { echo "BOOT TEST FAILED"; exit 1; }
