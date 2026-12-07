#!/usr/bin/env python3
# Rewrite android resource ids in smali with a map (pin_res_ids.py):
#   const vX, ID / const/high16 vX, ID   (high16 becomes const if needed)
#   .field ... :I = ID
#   .array-data 0x4 rows (little endian bytes)
#   .sparse-switch keys (kept sorted) and .packed-switch over ids (turned
#   into a sparse-switch when the keys stop being consecutive)
#
# usage: remap_ids.py MAP DIR_OR_FILE...    (edits *.smali in place)
import os, re, sys

m = {}
for l in open(sys.argv[1]):
    a, b = l.split()
    m[int(a, 16)] = int(b, 16)

CONST = re.compile(r'^(\s*)const(/high16)? (\w+), (-?0x[0-9a-f]+)$')
FIELD = re.compile(r'^(\.field .*:I = )(-?0x[0-9a-f]+)$')
SPARSE = re.compile(r'^(\s*)(-?0x[0-9a-f]+) -> (:\w+)$')
BYTE = re.compile(r'^(\s*)((?:-?0x[0-9a-f]+t ?){4})$')


def val(s):
    v = int(s, 16)
    return v & 0xffffffff


def fix_file(path):
    lines = open(path, encoding='utf-8').read().split('\n')
    out, n, i = [], 0, 0
    while i < len(lines):
        l = lines[i]
        c = CONST.match(l)
        if c:
            v = val(c.group(4))
            if v in m:
                nv = m[v]
                op = 'const/high16' if c.group(2) and nv & 0xffff == 0 else 'const'
                if c.group(2) and nv & 0xffff == 0:
                    lit = '0x%x' % nv
                else:
                    lit = '0x%x' % nv
                out.append('%s%s %s, %s' % (c.group(1), op, c.group(3), lit))
                n += 1
                i += 1
                continue
        f = FIELD.match(l)
        if f and val(f.group(2)) in m:
            out.append('%s0x%x' % (f.group(1), m[val(f.group(2))]))
            n += 1
            i += 1
            continue
        s = l.strip()
        if s == '.array-data 0x4':
            out.append(l)
            i += 1
            while lines[i].strip() != '.end array-data':
                b = BYTE.match(lines[i])
                if b:
                    bs = [val(x[:-1]) & 0xff for x in b.group(2).split()]
                    v = bs[0] | bs[1] << 8 | bs[2] << 16 | bs[3] << 24
                    if v in m:
                        nv = m[v]
                        lines[i] = b.group(1) + ' '.join('0x%xt' % ((nv >> (8 * k)) & 0xff) for k in range(4))
                        n += 1
                out.append(lines[i])
                i += 1
            continue
        if s.startswith('.sparse-switch'):
            out.append(l)
            i += 1
            rows = []
            while lines[i].strip() != '.end sparse-switch':
                r = SPARSE.match(lines[i])
                k = val(r.group(2))
                if k in m:
                    k = m[k]
                    n += 1
                rows.append((k, r.group(1), r.group(3)))
                i += 1
            for k, ind, lab in sorted(rows, key=lambda x: x[0] - (1 << 32) if x[0] & 0x80000000 else x[0]):
                out.append('%s0x%x -> %s' % (ind, k, lab))
            continue
        if s.startswith('.packed-switch '):
            base = val(s.split()[1])
            j = i + 1
            labs = []
            while lines[j].strip() != '.end packed-switch':
                labs.append(lines[j].strip())
                j += 1
            keys = [(base + k) & 0xffffffff for k in range(len(labs))]
            if any(k in m for k in keys):
                nk = [m.get(k, k) for k in keys]
                ind = l[:len(l) - len(l.lstrip())]
                if all(nk[k] == nk[0] + k for k in range(len(nk))):
                    out.append('%s.packed-switch 0x%x' % (ind, nk[0]))
                    out.extend(lines[i + 1:j + 1])
                else:
                    out.append(ind + '.sparse-switch')
                    for k, lab in sorted(zip(nk, labs)):
                        out.append('%s    0x%x -> %s' % (ind, k, lab))
                    out.append(ind + '.end sparse-switch')
                    # the switch instruction must change too: fixed below
                    sw_fix.add((path, lab_of_table(lines, i)))
                n += 1
                i = j + 1
                continue
        out.append(l)
        i += 1
    if n:
        text = '\n'.join(out)
        for p, tl in list(sw_fix):
            if p == path and tl:
                text = re.sub(r'packed-switch (\w+), %s\n' % re.escape(tl),
                              r'sparse-switch \1, %s\n' % tl, text)
        open(path, 'w', encoding='utf-8').write(text)
    return n


def lab_of_table(lines, i):
    """label just before a .packed-switch table (':pswitch_data_N')"""
    k = i - 1
    while k >= 0 and not lines[k].strip():
        k -= 1
    t = lines[k].strip()
    return t if t.startswith(':') else None


sw_fix = set()
total = files = 0
for top in sys.argv[2:]:
    paths = [top] if os.path.isfile(top) else \
        [os.path.join(r, f) for r, _, fs in os.walk(top) for f in fs if f.endswith('.smali')]
    for p in paths:
        k = fix_file(p)
        if k:
            files += 1
            total += k
print('remapped %d ids in %d files' % (total, files))
