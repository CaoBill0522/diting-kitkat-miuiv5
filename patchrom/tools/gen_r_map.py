#!/usr/bin/env python3
# Map the resource ids of a decoded framework (its com/android/internal/R$*
# classes give name -> id) to the ids of an aapt dump, by name.
# usage: gen_r_map.py FRAMEWORK_JAR_OUT TARGET_DUMP MAP_OUT
import glob, os, re, sys
src, dump, out = sys.argv[1:4]
tgt = {}
for l in open(dump):
    mo = re.search(r'spec resource (0x[0-9a-f]+) android:([^/]+)/([^:]+):', l)
    if mo:
        tgt[(mo.group(2), mo.group(3))] = int(mo.group(1), 16)
m = {}
for f in glob.glob(os.path.join(src, 'smali/com/android/internal/R$*.smali')):
    t = f.rsplit('$', 1)[1][:-6]
    for l in open(f):
        mo = re.match(r'\.field public static final (\w+):I = (0x[0-9a-f]+)$', l.strip())
        if mo and (t, mo.group(1)) in tgt:
            a, b = int(mo.group(2), 16), tgt[(t, mo.group(1))]
            if a != b:
                if m.get(a, b) != b:
                    sys.exit('conflict for 0x%x' % a)
                m[a] = b
with open(out, 'w') as f:
    for a, b in sorted(m.items()):
        f.write('0x%08x 0x%08x\n' % (a, b))
print('%d ids differ' % len(m))
