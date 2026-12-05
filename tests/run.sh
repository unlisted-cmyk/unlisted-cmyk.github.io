#!/usr/bin/env bash
# Log test runner.   Usage (from the repository root):   bash tests/run.sh ./logl-linux
#                    bash tests/run.sh ./logl --update      (rewrites the .out files: review them with `git diff`!)
# Each case runs the program and compares "stdout + exit code" with tests/NAME.out.
# CR characters are removed so the same files work on Windows (text-mode stdout).
BIN="${1:?usage: bash tests/run.sh ./logl [--update]}"
UPDATE="${2:-}"
cd "$(dirname "$0")/.." || exit 2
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

run_case t01_hello          t01_hello.log+
run_case t02_loop           t02_loop.log+
run_case t03_augassign      t03_augassign.log+
run_case t04_switch         t04_switch.log+
run_case t05_pin_virtual    t05_pin_virtual.log+
run_case t06_disk_inside    t06_disk_inside.log+
run_case t07_juego3d        t07_juego3d.log+
run_case t11_errors_nested  t11_errors_nested.log+
run_case t13_adc_virtual    t13_adc_virtual.log+
run_case t16_safe_on_error  t16_safe_on_error.log+
RT=1 run_case t18_tcp_loopback   t18_tcp_loopback.log+ --allow-net
run_case t19_udp_loopback   t19_udp_loopback.log+ --allow-net
RT=1 run_case t20_http_server_client t20_http_server_client.log+ --allow-net
RT=1 run_case t21_onnet_events   t21_onnet_events.log+ --allow-net
run_case e09_net_noperm     e09_net_noperm.log+
run_case e10_http_noperm    e10_http_noperm.log+
run_case x01_example_motor   ../docs/examples/motor_mosfet.log++ --check
run_case x02_example_hbridge ../docs/examples/hbridge.log++ --check
run_case x03_example_servo   ../docs/examples/servo.log++ --check
run_case x04_example_pwm_led ../docs/examples/pwm_led.log++ --check
run_case x05_example_button ../docs/examples/button_event.log++ --check
run_case e11_net_badops     e11_net_badops.log+ --check
RT=1 run_case t12_pwm_virtual    t12_pwm_virtual.log+
RT=1 run_case t14_onpin_virtual  t14_onpin_virtual.log+
RT=1 run_case t15_watchdog       t15_watchdog.log+
run_case e01_case_outside   e01_case_outside.log+ --check
run_case e02_undeclared_aug e02_undeclared_aug.log+
run_case t08_i2c_virtual    t08_i2c_virtual.log+
run_case t09_spi_loopback   t09_spi_loopback.log+
run_case t10_uart_loopback  t10_uart_loopback.log+
run_case e06_bus_badop      e06_bus_badop.log+ --check
run_case e03_disk_escape    e03_disk_escape.log+
run_case e03_disk_allowed   e03_disk_escape.log+ --allow-disk
# v2.2 bytecode VM: the .out files of these cases were produced by the old tree-walking engine (--no-bytecode) and must be identical with the VM
run_case t24_bc_flow        t24_bc_flow.log+
run_case t25_bc_expr        t25_bc_expr.log+
run_case t26_bc_errors      t26_bc_errors.log+
run_case t27_bc_calls       t27_bc_calls.log+
RT=1 run_case t28_bc_task_yield t28_bc_task_yield.log+
# v2.3 Os: / Lib: / Import with LOGL_PATH (Linux and macOS: they need sh, cat, echo; Lib also needs a build that can dlopen)
if [ "$HOST" = unix ]; then
  run_case t30_os_run         t30_os_run.log+ --allow-os
  run_case t31_os_spawn       t31_os_spawn.log+ --allow-os
  run_case e12_os_noperm      e12_os_noperm.log+
  run_case e13_lib_noperm     e13_lib_noperm.log+
  LOGL_PATH=tests/libs run_case t33_import_path t33_import_path.log+
  if [ "$(uname -s)" = Linux ]; then
    printf '<log+>\nLib:Open("Path;libm.so.6";"Id;m")\n' > tests/.probe.log+
    if "$BIN" tests/.probe.log+ --no-window --plain --allow-ffi >/dev/null 2>&1; then run_case t32_lib_ffi t32_lib_ffi.log+ --allow-ffi
    else echo "SKIP  t32_lib_ffi (this build cannot dlopen: static musl?)"; fi
    rm -f tests/.probe.log+
  fi
fi

run_native t29_native_ui   t29_native_ui.log+ t29_native_ui.script
run_native t29_native_ui_tree t29_native_ui.log+ t29_native_ui.script --no-bytecode
# Pin virtual (no --hw) works everywhere; --hw tests only make sense where real GPIO code exists (Linux/macOS builds).
run_case e04_pin_virtual    e04_pin_noperm.log+
if [ "$HOST" = unix ]; then
  run_case e04_pin_denied    e04_pin_noperm.log+ --hw
  run_case e07_bus_noperm    e07_bus_noperm.log+ --hw
  RT=1 run_case t17_fakegpio_hw t17_fakegpio_hw.log+ --fake-gpio --allow-pins
  run_case e08_fakegpio_noperm t17_fakegpio_hw.log+ --fake-gpio
  run_case e05_admin_denied  e05_admin_run.log-  --hw
  run_case e05_admin_allowed e05_admin_run.log-  --hw --allow-raw
fi

# v2.4 --bare: Log- -> C.  The hosted runtime must print exactly what the interpreter prints; the freestanding build must compile and link.
run_bare() {
  local name="$1" file="$2" want got
  rm -rf "tests/.bare_$name"
  want="$("$BIN" "tests/$file" --no-window --plain --no-wait --hw 2>&1 </dev/null | tr -d '\r' | sed '1{/^Compiled with/d}' | sed '/^\(FINISHED\|STOPPED\)/,$d')"
  if ! "$BIN" --bare "tests/$file" --hosted --build -o "tests/.bare_$name" >/dev/null 2>"tests/.bare_$name.err"; then got="bare compile failed: $(head -3 "tests/.bare_$name.err")"
  else got="$("tests/.bare_$name/host_run" 2>&1 </dev/null)"; fi
  rm -rf "tests/.bare_$name" "tests/.bare_$name.err"
  if [ "$UPDATE" = "--update" ]; then echo "skip   $name (compared live, no .out)"; return; fi
  if [ "$got" = "$want" ]; then echo "PASS  $name"; pass=$((pass+1))
  else echo "FAIL  $name"; fail=$((fail+1)); diff <(printf '%s\n' "$got") <(printf '%s\n' "$want") | head -8; fi
}
run_bare_build() {   # freestanding x86-64 build of a Log- program: must compile and link, and the multiboot header must be valid
  local name="$1" file="$2"
  rm -rf "tests/.kern_$name"
  if "$BIN" --bare "tests/$file" --build -o "tests/.kern_$name" >/dev/null 2>"tests/.kern_$name.err" && [ -s "tests/.kern_$name/kernel32.elf" ] && \
     python3 -c "import struct,sys;d=open(sys.argv[1],'rb').read(8192+4096);i=d.find(struct.pack('<I',0x1BADB002));m,f,c=struct.unpack('<III',d[i:i+12]);sys.exit(0 if i>=0 and i<8192+4096 and (m+f+c)&0xffffffff==0 else 1)" "tests/.kern_$name/kernel32.elf"; then
    echo "PASS  $name"; pass=$((pass+1))
  else echo "FAIL  $name"; fail=$((fail+1)); head -5 "tests/.kern_$name.err"; fi
  rm -rf "tests/.kern_$name" "tests/.kern_$name.err"
}
if [ "$(uname -s)" = Linux ] && command -v cc >/dev/null 2>&1; then   # bare tests: Linux only (hosted runtime + x86-64 freestanding build); not verified on macOS/Windows
  run_bare b01_core      b01_core.log-
  run_bare b02_text_flow b02_text_flow.log-
  run_bare b04_strings   b04_strings.log-
  case "$(uname -m)" in x86_64|amd64) command -v objcopy >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1 && run_bare_build b03_kernel_build b03_hello_os.log-;; esac
  rm -rf tests/.bare_b05; got="$("$BIN" --bare tests/b05_ext.log- --with tests/b05_ext.c --hosted --build -o tests/.bare_b05 >/dev/null 2>&1 && tests/.bare_b05/host_run 2>&1)"; rm -rf tests/.bare_b05
  if [ "$got" = "$(printf 'triple=42\naddmul=20')" ]; then echo "PASS  b05_ext_c"; pass=$((pass+1)); else echo "FAIL  b05_ext_c"; fail=$((fail+1)); echo "$got" | head -3; fi
  got="$("$BIN" --bare tests/e14_bare_unsupported.log- -o tests/.bare_e14 2>&1 </dev/null; echo "rc=$?")"; rm -rf tests/.bare_e14
  case "$got" in *"task is not supported by the bare-metal compiler"*"rc=2") echo "PASS  e14_bare_unsupported"; pass=$((pass+1));; *) echo "FAIL  e14_bare_unsupported"; fail=$((fail+1)); echo "$got" | head -3;; esac
fi

[ "$UPDATE" = "--update" ] && exit 0
echo "---- $pass passed, $fail failed"
[ "$fail" -eq 0 ]
