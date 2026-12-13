#!/bin/sh
# Builds the REAL interpreter (logl.c) against libk, with no libc, as an ordinary Linux program: the same C-library code that runs inside the OS.
#   sh os/bare/libk/test_host.sh logl.c out/logl-k      then:  bash tests/run.sh out/logl-k
set -e
D=$(cd "$(dirname "$0")" && pwd); SRC=${1:-logl.c}; OUT=${2:-logl-k}
CF="-std=gnu11 -O2 -w -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie -mno-red-zone -march=x86-64 -mno-avx -fcf-protection=none -fno-asynchronous-unwind-tables -fno-tree-loop-distribute-patterns"
T=$(mktemp -d)
gcc $CF -Dmain=logl_bare_main -DLOGL_BARE -c "$SRC" -o $T/logl.o
for f in lk_core lk_math lk_printf lk_fs lk_store lk_thread; do gcc $CF -I"$D" -DLIBK_MEMFUNCS -c "$D/$f.c" -o $T/$f.o; done
gcc $CF -I"$D" -c "$D/hal_linux.c" -o $T/hal.o
gcc -nostdlib -static -no-pie -o "$OUT" $T/logl.o $T/lk_*.o $T/hal.o -lgcc
echo "built $OUT"
