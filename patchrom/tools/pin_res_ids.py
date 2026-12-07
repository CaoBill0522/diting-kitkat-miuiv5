#!/usr/bin/env python3
# Give our framework-res MIUI's resource ids.
#
# MIUI's framework smali and its prebuilt apps carry internal android
# resource ids (javac inlines com.android.internal.R constants) from MIUI's
# own 4.4.2 framework-res; ours (4.4.4) numbers 2700+ internal resources
# differently. So rebuild our framework-res with every name MIUI also has
# pinned to MIUI's id, ours-only names moved above MIUI's range, and write
# the old->new map for our smali (remap_ids.py).
#
# usage: pin_res_ids.py THEIR_DUMP OUR_DUMP PUBLIC_XML MAP_OUT
#   *_DUMP: `aapt d resources framework-res.apk | grep "spec resource"`
#     (THEIR = MIUI's framework-res, OUR = our built one with the overlay)
#   PUBLIC_XML: framework-res/res/values/public.xml of the workspace, rewritten
import re, sys
from collections import defaultdict

their_dump, our_dump, public_xml, map_out = sys.argv[1:5]
overlays = sys.argv[5:]       # aapt -S overlay res dirs, highest priority first


def load(f):
    d = {}
    for l in open(f):
        m = re.search(r'spec resource (0x[0-9a-f]+) android:([^/]+)/([^:]+):', l)
        if m:
            d[(m.group(2), m.group(3))] = int(m.group(1), 16)
    return d


their = load(their_dump)
built = load(our_dump)          # names our build defines (incl. MIUI overlay)

pub_re = re.compile(r'<public type="([^"]+)" name="([^"]+)" id="(0x[0-9a-f]+)" />')
lines = open(public_xml).read().split('\n')
ours = {}
for l in lines:
    m = pub_re.search(l)
    if m:
        ours[(m.group(1), m.group(2))] = int(m.group(3), 16)

used = set(their.values())
top = defaultdict(int)                    # next free entry per type
for (t, n), v in their.items():
    top[v >> 16] = max(top[v >> 16], (v & 0xffff) + 1)

new = {}
remap = {}
# apktool's placeholders for holes in our table: not real resources
ours = {k: v for k, v in ours.items() if not k[1].startswith('APKTOOL_DUMMY_')}
for key, old in ours.items():
    if key in their:
        v = their[key]
    else:                                 # ours only: above MIUI's range
        tid = old >> 16
        v = (tid << 16) | top[tid]
        top[tid] += 1
        assert v not in used
        used.add(v)
    new[key] = v
    if v != old:
        remap[old] = v
# MIUI's own additions (res-overlay) that our build defines: pin as well
added = 0
for key, v in their.items():
    if key not in new and key in built:
        new[key] = v
        added += 1

# aapt checks public ids before merging the overlay, against what the base
# res defines in any configuration, and wants each type dense: give every
# pinned name the base does not define a placeholder (an overlay value wins)
import os
res = os.path.dirname(os.path.dirname(public_xml))
defined = set()
VAL = re.compile(r'<(?:item type="([\w-]+)"|([\w-]+)(?: [^>]*)?) name="([^"]+)"')
for d in os.listdir(res):
    path = os.path.join(res, d)
    if d.startswith('values'):
        for f in os.listdir(path):
            if f in ('public.xml', 'kk_fill.xml'):
                continue
            for mo in VAL.finditer(open(os.path.join(path, f), encoding='utf-8').read()):
                t = mo.group(1) or mo.group(2)
                # attr <enum>/<flag> names are implicit ids in aapt; a second
                # <item type="id"> for one makes aapt segfault
                t = {'string-array': 'array', 'integer-array': 'array', 'array': 'array',
                     'declare-styleable': None, 'enum': 'id', 'flag': 'id'}.get(t, t)
                if t:
                    defined.add((t, mo.group(3)))
    else:
        t = d.split('-')[0]
        for f in os.listdir(path):
            defined.add((t, f.split('.')[0]))
DUMMY = {'id': '<item type="id" name="%s" />', 'bool': '<bool name="%s">false</bool>',
         'integer': '<integer name="%s">0</integer>', 'string': '<string name="%s"></string>',
         'dimen': '<dimen name="%s">0dp</dimen>', 'color': '<color name="%s">#00000000</color>',
         'drawable': '<drawable name="%s">#00000000</drawable>',
         'layout': '<item type="layout" name="%s">@layout/simple_list_item_1</item>'}
for key, v in their.items():               # MIUI names we lack entirely
    if key not in new:
        new[key] = v
# holes left in MIUI's table (entries its dump does not list): placeholders
tname = {}
for (t, n), v in new.items():
    tname[v >> 16] = t
per = defaultdict(set)
for v in new.values():
    per[v >> 16].add(v & 0xffff)
for tid, ix in per.items():
    for k in range(max(ix) + 1):
        if k not in ix:
            new[(tname[tid], 'kk_hole_%04x' % k)] = (tid << 16) | k
# a name an overlay defines as a file (layout, color state list, drawable
# xml): a values placeholder of the same name clashes with it ("already
# defined"), so copy the overlay's file into the base res instead
import shutil
ovfile = {}
for o in reversed(overlays):              # highest priority wins
    if not os.path.isdir(o):
        continue
    for d in os.listdir(o):
        if d.startswith('values'):
            continue
        for f in os.listdir(os.path.join(o, d)):
            ovfile.setdefault((d.split('-')[0], f.split('.')[0]), {})[d] = os.path.join(o, d, f)
copied = 0
fill = []
for key in sorted(new):
    t, n = key
    if key in defined:
        continue
    if key in ovfile:
        for d, src in ovfile[key].items():
            os.makedirs(os.path.join(res, d), exist_ok=True)
            shutil.copy(src, os.path.join(res, d, os.path.basename(src)))
        copied += 1
        continue
    if t not in DUMMY:
        sys.exit('cannot fill %s/%s' % key)
    fill.append(DUMMY[t] % n)
with open(os.path.join(os.path.dirname(public_xml), 'kk_fill.xml'), 'w') as f:
    f.write('<?xml version="1.0" encoding="utf-8"?>\n<!-- pin_res_ids.py: keeps public ids dense -->\n<resources>\n')
    for l in fill:
        f.write('    %s\n' % l)
    f.write('</resources>\n')
# dense check
from collections import defaultdict as dd
per = dd(list)
for key, v in new.items():
    per[v >> 16].append(v & 0xffff)
for tid, ix in sorted(per.items()):
    if max(ix) + 1 != len(ix):
        print('type 0x%02x: %d names, max index %d (holes)' % (tid, len(ix), max(ix)))

# old ids must map to distinct new ids and stay in their type
assert len(set(new.values())) == len(new), 'duplicate ids'
out = ['<?xml version="1.0" encoding="utf-8"?>', '<resources>']
for (t, n), v in sorted(new.items(), key=lambda kv: kv[1]):
    out.append('    <public type="%s" name="%s" id="0x%08x" />' % (t, n, v))
out.append('</resources>')
open(public_xml, 'w').write('\n'.join(out) + '\n')
with open(map_out, 'w') as f:
    for o, v in sorted(remap.items()):
        f.write('0x%08x 0x%08x\n' % (o, v))
print('pinned %d (%d changed ids, %d ours-only moved, %d MIUI additions, %d fillers, %d overlay files copied)'
      % (len(new), len(remap), sum(1 for k in ours if k not in their), added, len(fill), copied))
