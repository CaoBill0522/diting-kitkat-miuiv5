#!/usr/bin/env python3
# List methods MIUI changed (base -> miui) whose body in our original smali
# differs from base: there the 3-way patch may have put MIUI's register
# numbers into code with a different allocation.
# usage: suspect_methods.py BASE_DIR MIUI_DIR OURS_ORIG_DIR   (dirs hold *.jar.out)
import os, re, sys

def methods(path):
    out, cur, name = {}, None, None
    try:
        lines = open(path, encoding='utf-8', errors='replace').read().split('\n')
    except FileNotFoundError:
        return None
    for l in lines:
        s = l.strip()
        if not s or s.startswith('.line') or s.startswith('#'):
            continue
        if s.startswith('.method'):
            name, cur = s, []
        elif s.startswith('.end method'):
            out[name] = '\n'.join(cur)
            name = cur = None
        elif cur is not None:
            if s.startswith(('.local', '.end local', '.restart local', '.prologue', '.parameter', '.end parameter')):
                continue
            cur.append(s)
    return out

base, miui, ours = sys.argv[1:4]
n = 0
for root, _, files in os.walk(miui):
    for f in files:
        if not f.endswith('.smali'):
            continue
        rel = os.path.relpath(os.path.join(root, f), miui)
        b = methods(os.path.join(base, rel))
        if b is None:
            continue
        m = methods(os.path.join(miui, rel))
        o = methods(os.path.join(ours, rel))
        for k, body in m.items():
            if k in b and b[k] != body:
                if o is None or k not in o:
                    print('MISSING\t%s\t%s' % (rel, k)); n += 1
                elif o[k] != b[k]:
                    print('DIFF\t%s\t%s' % (rel, k)); n += 1
print('total', n, file=sys.stderr)
