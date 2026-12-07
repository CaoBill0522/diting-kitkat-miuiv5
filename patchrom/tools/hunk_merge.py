#!/usr/bin/env python3
# Per-hunk 3-way merge for methods whose code differs between patchrom's base
# and ours, so that `patch` may have inserted MIUI's lines with base's
# registers and labels.
#
# A method is a list of entries (instruction, directive or whole switch /
# array table) with the labels defined just before each entry. Entries of
# MIUI, base and ours are aligned on their text with registers and labels
# normalized. For every MIUI change (miui entries replacing base entries):
#   - the base entries must be aligned with ours (else: REVIEW),
#   - registers are translated miui -> base -> ours with the pairs the aligned
#     entries around the change give,
#   - labels: a MIUI label is identified with one of ours when aligned entries
#     reference both at the same operand, or both are the single label of
#     aligned entries; a label MIUI defines on an entry it adds moves our
#     equivalent there (or is new, suffixed _kk).
#
# usage: hunk_merge.py BASE MIUI OURS_ORIG DST [--apply] [--only SUBSTR] [--show]
#        [--force SIG_SUBSTR,...]  skip the liveness check (checked by hand)
#   With --apply, a method left for REVIEW gets our original body back (no
#   half-applied MIUI change); fix those by hand afterwards.
import difflib, os, re, sys

REG = re.compile(r'\b([vp])(\d+)\b')
# a label reference: after whitespace or '{' (not the ':' of a field type);
# MIUI's own labels are not all hex-numbered (:cond_miui)
LAB = re.compile(r'(?<![^\s{]):[A-Za-z_]\w*')
DEBUG = ('.line', '.local', '.end local', '.restart local', '.prologue',
         '.parameter', '.end parameter', '#')
STR = re.compile(r'("(?:[^"\\]|\\.)*")')


class Entry:
    def __init__(self, text, labels, new=False):
        self.text, self.labels, self.new = text, labels, new


def entries_of(lines):
    out, pending, i = [], [], 0
    while i < len(lines):
        t = lines[i].strip()
        if t.startswith(('.packed-switch', '.sparse-switch', '.array-data')):
            j = i
            end = '.end ' + t.split()[0][1:]
            while lines[j].strip() != end:
                j += 1
            out.append(Entry('\n'.join(l.strip() for l in lines[i:j + 1]), pending))
            pending, i = [], j + 1
            continue
        if t.startswith(':'):
            pending.append(t)
        else:
            out.append(Entry(t, pending))
            pending = []
        i += 1
    if pending:
        out.append(Entry('', pending))     # labels at the very end
    return out


def parse(path):
    try:
        lines = open(path, encoding='utf-8').read().split('\n')
    except FileNotFoundError:
        return None, None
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
                body.append(t)
            out[s] = (i, j, loc, body)
            i = j
        i += 1
    return lines, out


def nostr(t):
    return STR.sub('""', t)


def norm(t):
    return LAB.sub('L', REG.sub('R', nostr(t)))


def align(a, b, key=None):
    key = key or norm
    sm = difflib.SequenceMatcher(None, [key(e.text) for e in a], [key(e.text) for e in b],
                                 autojunk=False)
    m = {}
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag == 'equal':
            for k in range(i2 - i1):
                m[i1 + k] = j1 + k
    return m, sm


def reg_window(a, b, amap, lo, hi):
    rmap = {}
    keys = [k for k in amap if lo - 80 <= k < hi + 80]
    for k in sorted(keys, key=lambda k: 0 if lo <= k < hi else min(abs(k - lo), abs(k - hi))):
        ra = REG.findall(nostr(a[k].text))
        rb = REG.findall(nostr(b[amap[k]].text))
        for (ka, na), (kb, nb) in zip(ra, rb):
            if ka == 'v':
                rmap.setdefault('v' + na, kb + nb)
    return rmap


def label_equiv(a, b, amap):
    """label of a -> label of b, from aligned references and definitions"""
    eq = {}
    for i, j in amap.items():
        for x, y in zip(LAB.findall(nostr(a[i].text)), LAB.findall(nostr(b[j].text))):
            eq.setdefault(x, y)
        if len(a[i].labels) == len(b[j].labels) == 1:
            eq.setdefault(a[i].labels[0], b[j].labels[0])
    return eq



WRITE_OPS = ('const', 'move', 'new-instance', 'new-array', 'iget', 'sget', 'aget',
             'instance-of', 'array-length', 'neg-', 'not-', 'int-to-', 'long-to-',
             'float-to-', 'double-to-', 'cmp')
BIN_OPS = ('add-', 'sub-', 'mul-', 'div-', 'rem-', 'and-', 'or-', 'xor-', 'shl-',
           'shr-', 'ushr-', 'rsub-')


def dest_and_reads(text):
    """(written register or None, [read registers]) of one entry"""
    t = nostr(text).split('\n')[0]
    op = t.split(' ', 1)[0]
    regs = ['%s%s' % r for r in REG.findall(t)]
    if not regs or op.startswith(('.', ':')):
        return None, regs
    if op.startswith('move-result') or op.startswith('move-exception'):
        return regs[0], []
    if op.startswith(WRITE_OPS) and not op.startswith('check-cast'):
        return regs[0], regs[1:]
    if op.startswith(BIN_OPS):
        if '/2addr' in op:
            return regs[0], regs
        return regs[0], regs[1:]
    return None, regs


def live_after(entries, start, reg, unknown=True):
    """True if reg may be read at entries[start:] before being written
    (linear scan, conservative: a jump target or the end counts as live
    only if a read comes first)"""
    for e in entries[start:]:
        d, rs = dest_and_reads(e.text)
        if reg in rs:
            return True
        if d == reg:
            return False
        if e.text.startswith(('return', 'throw')):
            return False
        # a _kk label is one of MIUI's, jumped to only from the hunk itself
        if e.text.startswith('goto') or any(not l.endswith('_kk') for l in e.labels):
            return unknown     # control flow joins or leaves: cannot tell
    return False


def merge_method(b, m, o, bloc, mloc, oloc, force=False):
    if None in (bloc, mloc, oloc):
        return None, 'no .locals'
    b, m, o = entries_of(b), entries_of(m), entries_of(o)
    bo, _ = align(b, o)
    # MIUI and base come from the same toolchain: align them on exact text, so
    # that equal-looking neighbours (if-nez v4, :cond_6 / :cond_7) keep apart
    mb, sm = align(m, b, key=lambda t: t)
    eq_mb = label_equiv(m, b, mb)
    eq_bo = label_equiv(b, o, bo)
    mdef = {l: j for j, e in enumerate(m) for l in e.labels}
    hunks = [op for op in sm.get_opcodes() if op[0] != 'equal']
    in_hunk = set()
    for _, j1, j2, i1, i2 in hunks:
        in_hunk.update(range(j1, j2))
    out = [Entry(e.text, list(e.labels)) for e in o]
    extra = [0]
    new_label = {}
    moved = set()

    def ours_label(x):
        """our label equivalent to MIUI label x, or None"""
        y = eq_mb.get(x)
        if y is not None and y in eq_bo:
            return eq_bo[y]
        j = mdef.get(x)
        if j is not None and j not in in_hunk and j in mb and mb[j] in bo:
            k = bo[mb[j]]
            if not out[k].labels:
                out[k].labels.append(x + '_kk')
            return out[k].labels[0]
        return None

    edits = []
    for _, j1, j2, i1, i2 in hunks:
        need = list(range(i1, i2)) + [k for k in (i1 - 1, i2) if 0 <= k < len(b)]
        if any(k not in bo for k in need):
            return None, 'hunk at base entry %d not aligned with ours' % i1
        mr = reg_window(m, b, mb, j1, j2)
        br = reg_window(b, o, bo, i1, i2)
        bad = []

        def rsub(mo):
            k, n = mo.group(1), int(mo.group(2))
            if k == 'p':
                return mo.group(0)
            x = 'v%d' % n
            y = mr.get(x)
            if y is None and n >= bloc:
                extra[0] = max(extra[0], n - bloc + 1)
                return 'v%d' % (oloc + n - bloc)
            z = br.get(y) if y and y.startswith('v') else None
            if z is None:
                bad.append(x)
                return x
            return z

        def lsub(mo):
            x = mo.group(0)
            y = ours_label(x)
            if y is not None:
                return y
            if mdef.get(x) in in_hunk:
                return new_label.setdefault(x, x + '_kk')
            bad.append(x)
            return x

        new = []
        for e in m[j1:j2]:
            parts = STR.split(e.text)
            t = ''.join(p if p.startswith('"') else LAB.sub(lsub, REG.sub(rsub, p)) for p in parts)
            labels = []
            for l in e.labels:
                y = ours_label(l)
                if y is not None:
                    moved.add(y)          # our label now sits on this entry
                    labels.append(y)
                else:
                    labels.append(new_label.setdefault(l, l + '_kk'))
            new.append(Entry(t, labels, new=True))
        if bad:
            return None, 'unmapped %s at base entry %d' % (sorted(set(bad)), i1)
        if i2 > i1:
            oi1, oi2 = bo[i1], bo[i2 - 1] + 1
        elif i1 < len(b):
            oi1 = oi2 = bo[i1]
        else:
            oi1 = oi2 = len(o)
        mw = [dest_and_reads(e.text)[0] for e in m[j1:j2]]
        edits.append((oi1, oi2, new, j2, mw))
    # a register the hunk writes must not hold something our code still
    # needs, unless MIUI's code needs it there too (the hunk computes it)
    for oi1, oi2, new, j2, mw in edits:
        for e, x in zip(new, mw):
            r = dest_and_reads(e.text)[0]
            if not r or not r.startswith('v') or not x:
                continue
            if not force and live_after(out, oi2, r) and not live_after(m, j2, x, unknown=False):
                return None, 'hunk writes %s (MIUI %s), live in ours after entry %d' % (r, x, oi2)
    edits = [e[:3] for e in edits]
    for oi1, oi2, new in sorted(edits, key=lambda e: (e[0], e[1]), reverse=True):
        carried = [l for e in out[oi1:oi2] for l in e.labels]
        if oi2 > oi1:
            if new:
                new[0].labels = carried + new[0].labels
            elif oi2 < len(out):
                out[oi2].labels = carried + out[oi2].labels
            else:
                out.append(Entry('', carried))
        out[oi1:oi2] = new
    # a moved label is defined on the new entry only
    for e in out:
        if not e.new:
            e.labels = [l for l in e.labels if l not in moved]
    seen = set()
    for e in out:
        for l in e.labels:
            if l in seen:
                return None, 'label %s defined twice' % l
            seen.add(l)
    body = []
    for e in out:
        body.extend(e.labels)
        if e.text:
            body.extend(e.text.split('\n'))
    used = set(LAB.findall(nostr('\n'.join(x for x in body if not x.startswith(':')))))
    undefined = used - seen
    if undefined:
        return None, 'undefined labels %s' % sorted(undefined)
    return (body, oloc + extra[0]), None


def main():
    base, miui, ours, dst = sys.argv[1:5]
    apply = '--apply' in sys.argv
    show = '--show' in sys.argv
    only = sys.argv[sys.argv.index('--only') + 1] if '--only' in sys.argv else None
    force = sys.argv[sys.argv.index('--force') + 1].split(',') if '--force' in sys.argv else []
    for root, _, files in os.walk(miui):
        for f in files:
            if not f.endswith('.smali'):
                continue
            rel = os.path.relpath(os.path.join(root, f), miui)
            if only and only not in rel:
                continue
            _, b = parse(os.path.join(base, rel))
            if b is None:
                continue
            _, m = parse(os.path.join(miui, rel))
            _, o = parse(os.path.join(ours, rel))
            dlines, d = parse(os.path.join(dst, rel))
            todo = []
            for sig, (_, _, mloc, mbody) in m.items():
                if sig not in b or b[sig][3] == mbody or o is None or sig not in o:
                    continue
                if o[sig][3] == b[sig][3]:
                    continue
                forced = any(x in sig for x in force)
                res, why = merge_method(b[sig][3], mbody, o[sig][3], b[sig][2], mloc, o[sig][2], forced)
                if res is None:
                    print('REVIEW %s %s :: %s' % (rel, sig[:90], why))
                    todo.append((sig, o[sig][3], o[sig][2]))   # back to ours
                    continue
                body, loc = res
                print('MERGED %s %s' % (rel, sig[:90]))
                if show:
                    for l in difflib.unified_diff(o[sig][3], body, lineterm='', n=2):
                        print('   ' + l)
                todo.append((sig, body, loc))
            if apply and todo:
                for sig, body, loc in todo:
                    _, d = parse_lines(dlines)
                    ds, de = d[sig][0], d[sig][1]
                    dlines[ds + 1:de] = ['    .locals %d' % loc] + ['    ' + x for x in body]
                open(os.path.join(dst, rel), 'w', encoding='utf-8').write('\n'.join(dlines))


def parse_lines(lines):
    import tempfile
    with tempfile.NamedTemporaryFile('w', suffix='.smali', delete=False, encoding='utf-8') as t:
        t.write('\n'.join(lines))
    r = parse(t.name)
    os.unlink(t.name)
    return r


main()
