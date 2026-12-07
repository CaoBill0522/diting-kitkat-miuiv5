#!/usr/bin/env python3
# For each method MIUI changed (BASE -> MIUI) whose body in our original
# smali (OURS_ORIG) differs from BASE: if the difference is only a consistent
# renaming of v-registers (our dx allocated them differently), rebuild the
# method from MIUI's version with the registers renamed to ours and write it
# into the patched tree (DST). Everything else is reported for review.
#
# usage: remap_methods.py BASE MIUI OURS_ORIG DST [--apply]
#   (each dir holds the *.jar.out trees)
import os, re, sys

REG = re.compile(r'\b([vp])(\d+)\b')
DEBUG = ('.line', '.local', '.end local', '.restart local', '.prologue',
         '.parameter', '.end parameter', '#')


def parse(path):
    """-> (text, {sig: (start, end, locals, [instr lines])})"""
    try:
        text = open(path, encoding='utf-8').read()
    except FileNotFoundError:
        return None, None
    lines = text.split('\n')
    out, i = {}, 0
    while i < len(lines):
        s = lines[i].strip()
        if s.startswith('.method'):
            j = i
            while not lines[j].strip().startswith('.end method'):
                j += 1
            loc, body = None, []
            for l in lines[i + 1:j]:
                t = l.strip()
                if t.startswith('.locals '):
                    loc = int(t.split()[1])
                    continue
                if not t or t.startswith(DEBUG):
                    continue
                if t.startswith('.registers'):
                    loc = ('registers', int(t.split()[1]))
                    continue
                body.append(t)
            out[s] = (i, j, loc, body)
            i = j
        i += 1
    return lines, out


def strip_strings(t):
    return re.sub(r'"(?:[^"\\]|\\.)*"', '""', t)


def reg_map(base, ours):
    """v-register map base->ours if the bodies differ only by renaming."""
    if len(base) != len(ours):
        return None, 'length %d vs %d' % (len(base), len(ours))
    m, inv = {}, {}
    for a, b in zip(base, ours):
        sa, sb = strip_strings(a), strip_strings(b)
        if REG.sub('R', sa) != REG.sub('R', sb):
            return None, 'code: %s | %s' % (a, b)
        ra, rb = REG.findall(sa), REG.findall(sb)
        for (ka, na), (kb, nb) in zip(ra, rb):
            if ka != kb:
                return None, 'v/p mix: %s | %s' % (a, b)
            x, y = ka + na, kb + nb
            if ka == 'p':
                if x != y:
                    return None, 'param differs'
                continue
            if m.setdefault(x, y) != y or inv.setdefault(y, x) != x:
                return None, 'inconsistent %s->%s/%s' % (x, m.get(x), y)
        # range operands {vA .. vB} need contiguous mapping
        for rng in re.findall(r'\{v(\d+) \.\. v(\d+)\}', sa):
            lo, hi = int(rng[0]), int(rng[1])
            k = int(m['v%d' % lo][1:]) - lo
            for r in range(lo, hi + 1):
                if 'v%d' % r in m and int(m['v%d' % r][1:]) - r != k:
                    return None, 'range not contiguous'
    return m, None


def remap_body(lines, m, base_locals, our_locals):
    """Rename v-registers in MIUI's method lines (debug lines dropped)."""
    out, unknown = [], set()
    for l in lines:
        t = l.strip()
        if not t or t.startswith(DEBUG):
            continue
        if t.startswith('.locals'):
            out.append('    .locals %d' % our_locals)
            continue
        def sub(mo):
            k, n = mo.group(1), mo.group(2)
            if k == 'p':
                return mo.group(0)
            x = 'v' + n
            if x in m:
                return m[x]
            # a register the base method never touched: keep a free one above
            # ours (bump .locals)
            unknown.add(x)
            return x
        if t.startswith(('const-string', 'const-class')) or '"' in t:
            # do not touch registers inside string literals
            parts = re.split(r'("(?:[^"\\]|\\.)*")', t)
            t = ''.join(p if p.startswith('"') else REG.sub(sub, p) for p in parts)
        else:
            t = REG.sub(sub, t)
        out.append('    ' + t if not t.startswith(':') else '    ' + t)
    return out, unknown


def main():
    base, miui, ours, dst = sys.argv[1:5]
    apply = '--apply' in sys.argv
    for root, _, files in os.walk(miui):
        for f in files:
            if not f.endswith('.smali'):
                continue
            rel = os.path.relpath(os.path.join(root, f), miui)
            _, b = parse(os.path.join(base, rel))
            if b is None:
                continue
            mlines, m = parse(os.path.join(miui, rel))
            _, o = parse(os.path.join(ours, rel))
            dlines, d = parse(os.path.join(dst, rel))
            changed = False
            for sig, (ms, me, mloc, mbody) in m.items():
                if sig not in b or b[sig][3] == mbody:
                    continue
                if o is None or sig not in o:
                    print('MISSING %s %s' % (rel, sig[:100]))
                    continue
                if o[sig][3] == b[sig][3]:
                    continue          # identical: the patch applied exactly
                rm, why = reg_map(b[sig][3], o[sig][3])
                if rm is None:
                    print('REVIEW  %s %s :: %s' % (rel, sig[:90], why[:160]))
                    continue
                bl, ol = b[sig][2], o[sig][2]
                if not isinstance(bl, int) or not isinstance(ol, int):
                    print('REVIEW  %s %s :: .registers' % (rel, sig[:90]))
                    continue
                # MIUI may use more locals than base
                body, unknown = remap_body(mlines[ms + 1:me], rm, bl, max(ol, ol + (mloc - bl)))
                if unknown:
                    print('REVIEW  %s %s :: new registers %s' % (rel, sig[:90], sorted(unknown)))
                    continue
                print('REMAP   %s %s (%d regs)' % (rel, sig[:90], len(rm)))
                if apply:
                    ds, de = d[sig][0], d[sig][1]
                    dlines[ds + 1:de] = body
                    changed = True
                    _, d = parse_lines(dlines)
            if changed:
                open(os.path.join(dst, rel), 'w', encoding='utf-8').write('\n'.join(dlines))


def parse_lines(lines):
    import tempfile
    with tempfile.NamedTemporaryFile('w', suffix='.smali', delete=False, encoding='utf-8') as t:
        t.write('\n'.join(lines))
    r = parse(t.name)
    os.unlink(t.name)
    return r


main()
