#!/usr/bin/env bash
# Compares the bytecode VM with the old tree walker.   Usage: bash tests/bench_bytecode.sh ./logl
BIN="${1:?usage: bash tests/bench_bytecode.sh ./logl}"; D="$(mktemp -d)"
cat > "$D/loop.log+" <<'EOT'
<log+>
Var:i("Value;0")
Var:s("Value;0")
While(i<3000000)
{
 Set:s("Value;s+i*2")
 Set:i("Value;i+1")
}
Print("s={s}")
EOT
for f in "" --no-bytecode; do s=$(date +%s.%N); "$BIN" "$D/loop.log+" --no-window --plain --no-wait $f | grep "s="; e=$(date +%s.%N); echo "  ${f:-bytecode}: $(echo "$e - $s" | bc) s"; done
rm -rf "$D"
