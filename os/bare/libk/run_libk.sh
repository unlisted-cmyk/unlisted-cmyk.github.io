#!/usr/bin/env bash
# Log test runner.   Same runner, but only the cases that make sense on the bare-metal C library (libk): no network, no fork/exec, no real hardware.
#   Usage: bash tests/run_libk.sh ./logl-k
#                    bash tests/run.sh ./logl --update      (rewrites the .out files: review them with `git diff`!)
# Each case runs the program and compares "stdout + exit code" with tests/NAME.out.
# CR characters are removed so the same files work on Windows (text-mode stdout).
BIN="${1:?usage: bash tests/run.sh ./logl [--update]}"
UPDATE="${2:-}"
cd "$(dirname "$0")/../../.." || exit 2
pass=0; fail=0
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) HOST=windows;; *) HOST=unix;; esac

# case NAME "file" extra-flags...      (run_rt = real time: the program really waits, needed for events / PWM / watchdog tests)
run_case() {
  local NW="--no-wait"; [ "${RT:-0}" = 1 ] && NW=""
  local name="$1" file="$2"; shift 2
  local got
  got="$( { "$BIN" "tests/$file" --no-window --plain $NW "$@" 2>&1 </dev/null; echo "rc=$?"; } | tr -d '\r')"
  if [ "$UPDATE" = "--update" ]; then printf '%s\n' "$got" > "tests/$name.out"; echo "updated $name"; return; fi
  if [ "$got" = "$(cat "tests/$name.out")" ]; then echo "PASS  $name"; pass=$((pass+1))
  else
    echo "FAIL  $name"; fail=$((fail+1))
    if command -v diff >/dev/null 2>&1; then diff <(printf '%s\n' "$got") "tests/$name.out" | head -8
    else echo "--- got:"; printf '%s\n' "$got" | head -8; echo "--- expected:"; head -8 "tests/$name.out"; fi   # MSYS2 has no diff
  fi
}

# v2.2 native window, headless "test" backend: LOGL_NW_SCRIPT drives the mouse/keyboard and takes a screenshot; the case compares the program output
# plus the checksum of the PNG (the compositor is integer-only and deterministic, so the picture must be identical on every system).
run_native() {
  local name="$1" file="$2" script="$3"; shift 3
  local got shot="tests/.native_shot.png"; rm -f "$shot"
  got="$( { LOGL_NW_SCRIPT="tests/$script" "$BIN" "tests/$file" --plain --no-browser "$@" 2>&1 </dev/null; echo "rc=$?"; [ -f "$shot" ] && echo "png=$(cksum < "$shot" | cut -d' ' -f1,2)"; } | tr -d '\r')"
  rm -f "$shot"
  if [ "$UPDATE" = "--update" ]; then printf '%s\n' "$got" > "tests/$name.out"; echo "updated $name"; return; fi
  if [ "$got" = "$(cat "tests/$name.out")" ]; then echo "PASS  $name"; pass=$((pass+1))
  else echo "FAIL  $name"; fail=$((fail+1)); diff <(printf '%s\n' "$got") "tests/$name.out" | head -8; fi
}

# a case is skipped when its files are not in the repository (so this runner never fails because of a missing optional test)
have() { [ -f "tests/$1" ] && [ -f "tests/$2.out" ]; }
c() { local n="$1" f="$2"; shift 2; if have "$f" "$n"; then run_case "$n" "$f" "$@"; else echo "SKIP  $n (not in this repository)"; fi; }
n() { local nm="$1" f="$2" s="$3"; shift 3; if have "$f" "$nm" && [ -f "tests/$s" ]; then run_native "$nm" "$f" "$s" "$@"; else echo "SKIP  $nm"; fi; }
c t01_hello t01_hello.log+
c t02_loop t02_loop.log+
c t03_augassign t03_augassign.log+
c t04_switch t04_switch.log+
c t05_pin_virtual t05_pin_virtual.log+
c t06_disk_inside t06_disk_inside.log+
c t07_juego3d t07_juego3d.log+
c t11_errors_nested t11_errors_nested.log+
c t13_adc_virtual t13_adc_virtual.log+
c t16_safe_on_error t16_safe_on_error.log+
c e01_case_outside e01_case_outside.log+ --check
c e02_undeclared_aug e02_undeclared_aug.log+
c t08_i2c_virtual t08_i2c_virtual.log+
c t09_spi_loopback t09_spi_loopback.log+
c t10_uart_loopback t10_uart_loopback.log+
c e06_bus_badop e06_bus_badop.log+ --check
c e03_disk_escape e03_disk_escape.log+
c e03_disk_allowed e03_disk_escape.log+ --allow-disk
c t24_bc_flow t24_bc_flow.log+
c t25_bc_expr t25_bc_expr.log+
c t26_bc_errors t26_bc_errors.log+
c t27_bc_calls t27_bc_calls.log+
RT=1 c t28_bc_task_yield t28_bc_task_yield.log+
c e12_os_noperm e12_os_noperm.log+
c e13_lib_noperm e13_lib_noperm.log+
LOGL_PATH=tests/libs c t33_import_path t33_import_path.log+
n t29_native_ui t29_native_ui.log+ t29_native_ui.script
n t29_native_ui_tree t29_native_ui.log+ t29_native_ui.script --no-bytecode
c e04_pin_virtual e04_pin_noperm.log+

echo "---- $pass passed, $fail failed"
[ "$fail" = 0 ]
