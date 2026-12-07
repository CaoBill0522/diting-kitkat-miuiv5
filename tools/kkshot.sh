#!/bin/bash
# Screenshot through the gralloc frame dump (screencap does not work here).
# usage: tools/kkshot.sh OUT.png [scale-step, default 3]
set -e
out=${1:?out.png}; step=${2:-3}
A="$(dirname "$0")/adbr"
# gralloc arms the dump on its 2 s stats tick and writes it on the frame after
# that, and an idle screen posts no frames: force repaints
# (SurfaceFlinger transaction 1004 = repaintEverything) for a few seconds.
$A shell "setprop debug.kk.dump $RANDOM; for i in 1 2 3 4 5; do service call SurfaceFlinger 1004 >/dev/null; sleep 1; done" >/dev/null
raw=$(mktemp)
$A pull /data/system/kkfb.raw "$raw" >/dev/null
python3 - "$raw" "$out" "$step" <<'PY'
import sys, zlib, struct
raw = open(sys.argv[1], 'rb').read(); step = int(sys.argv[3])
pitch, w = 4992, 1220; h = len(raw) // pitch
rows = []
for y in range(0, h, step):
    r = raw[y * pitch:y * pitch + w * 4]
    rows.append(b'\0' + b''.join(r[x * 4:x * 4 + 3] for x in range(0, w, step)))
W, H = len(range(0, w, step)), len(rows)
def chunk(t, b): return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b) & 0xffffffff)
open(sys.argv[2], 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', W, H, 8, 2, 0, 0, 0))
                              + chunk(b'IDAT', zlib.compress(b''.join(rows))) + chunk(b'IEND', b''))
PY
rm -f "$raw"
