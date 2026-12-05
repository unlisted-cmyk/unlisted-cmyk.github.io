#!/usr/bin/env bash
# Boot test: starts the image headless in QEMU and checks that Log, as PID 1, runs the self-test and powers off.
set -uo pipefail
cd "$(dirname "$0")/.."
LOG=os/out/boot.log
APPEND="logl.init=/tests_boot.log+ logl.exit=poweroff" timeout "${BOOT_TIMEOUT:-90}" os/run_qemu.sh serial > "$LOG" 2>&1 </dev/null
rc=$?
cat "$LOG" | tail -25
ok=1; for k in LOGOS-BOOT-START LOGOS-RUN LOGOS-MOUNT LOGOS-BOOT-OK; do grep -q "$k" "$LOG" || { echo "MISSING: $k"; ok=0; }; done
if [ $ok = 1 ]; then echo "BOOT TEST PASSED (qemu rc=$rc)"; else echo "BOOT TEST FAILED (qemu rc=$rc)"; exit 1; fi
