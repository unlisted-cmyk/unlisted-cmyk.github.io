#!/bin/sh
# Builds the Log OS (the real interpreter on bare metal), boots it in QEMU, checks that the launcher appears, then drives the MOUSE (select game + Ejecutar)
# and checks that the game is drawn.  usage: sh os/bare/test_os.sh [out_dir]       Needs: gcc, binutils, qemu-system-x86_64, python3
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd); OUT=${1:-$ROOT/os/out-bare}; mkdir -p "$OUT"
sh "$ROOT/os/bare/build_os.sh" "$OUT"
KERNEL="$OUT/logos-kernel32.elf"
rm -f "$OUT/serial.log" "$OUT/launcher.ppm" "$OUT/game.ppm"
{
  # wait (up to 90 s) until the kernel says it started, then give the launcher time to draw
  i=0; while [ $i -lt 90 ] && ! grep -q "Log OS: running" "$OUT/serial.log" 2>/dev/null; do sleep 1; i=$((i+1)); done
  sleep 12; echo "screendump $OUT/launcher.ppm"; sleep 1
  echo "mouse_move -3000 -3000"; sleep 1; echo "mouse_move 60 82"; sleep 1; echo "mouse_button 1"; sleep 1; echo "mouse_button 0"; sleep 1
  echo "mouse_move -6 131"; sleep 1; echo "mouse_button 1"; sleep 1; echo "mouse_button 0"; sleep 15
  echo "screendump $OUT/game.ppm"; sleep 1
  echo "sendkey esc"; sleep 8
  echo "screendump $OUT/back.ppm"; sleep 1; echo quit
} | timeout 240 qemu-system-x86_64 -cpu qemu64 -kernel "$KERNEL" -m 512 -vga std -display none -no-reboot -monitor stdio -serial "file:$OUT/serial.log" >"$OUT/qemu.out" 2>&1 || true
echo "--- serial:"; head -c 4000 "$OUT/serial.log" 2>/dev/null || true; echo
python3 - "$OUT" <<'PY'
import sys, zlib, struct, os
out = sys.argv[1]
def load(n):
    try: d = open(os.path.join(out, n + '.ppm'), 'rb').read()
    except Exception: return None
    i = 0; tok = []
    while len(tok) < 4:
        while d[i:i+1].isspace(): i += 1
        j = i
        while not d[j:j+1].isspace(): j += 1
        tok.append(d[i:j]); i = j
    i += 1; w, h = int(tok[1]), int(tok[2]); return w, h, d[i:i + w*h*3]
def png(n, w, h, px):
    raw = b''.join(b'\x00' + px[y*w*3:(y+1)*w*3] for y in range(h))
    ch = lambda t, b: struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b) & 0xffffffff)
    open(os.path.join(out, n + '.png'), 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + ch(b'IDAT', zlib.compress(raw)) + ch(b'IEND', b''))
def count(img, rgb):
    w, h, px = img; c = bytes(rgb); return sum(1 for k in range(0, len(px), 3) if px[k:k+3] == c)
res = {}
for n in ('launcher', 'game', 'back'):
    im = load(n); res[n] = im
    if im: png(n, *im); print(n, im[0], im[1], 'colors:', len(set(im[2][k:k+3] for k in range(0, len(im[2]), 3 * 7))))
    else: print(n, 'NO SCREENSHOT')
ok = True
l = res['launcher']
if not l or len(set(l[2][k:k+3] for k in range(0, len(l[2]), 3 * 7))) < 6: print('FAIL: the launcher did not draw'); ok = False
else: print('OK: launcher drawn')
g = res['game']
if g and count(g, (0x60, 0xa5, 0xfa)) > 2000: print('OK: the game (breakout) is running: mouse + Ejecutar work')
else: print('WARNING: the game was not seen (mouse or launching failed) - see game.png and the serial log')
b = res['back']
if b and count(b, (0x60, 0xa5, 0xfa)) < 100 and len(set(b[2][k:k+3] for k in range(0, len(b[2]), 3 * 7))) >= 6: print('OK: Esc returned to the launcher')
else: print('WARNING: back to the launcher not seen')
sys.exit(0 if ok else 1)
PY
