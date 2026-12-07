#!/usr/bin/env python
"""Change one dimension value in a compiled (binary) XML inside an apk.

usage: axml_set_dim.py APK ENTRY OLD NEW
  OLD/NEW like -6dip, 0dip, 2.5dp (whole and .5 values, dip/dp/px/sp)

The attribute's typed value (Res_value: size 8, dataType 0x05 = dimension)
holding OLD must occur exactly once in ENTRY; it is replaced by NEW and the
apk is rewritten with every other entry as it was (sign it afterwards).
Used for MIUI layout constants that only make sense on Xiaomi's phones.
"""
import struct, sys, zipfile, shutil, re

UNITS = {'px': 0, 'dip': 1, 'dp': 1, 'sp': 2}

def complex_dim(s):
    m = re.match(r'^(-?\d+(?:\.\d+)?)(px|dip|dp|sp)$', s)
    if not m:
        raise SystemExit('bad dimension ' + s)
    v, unit = float(m.group(1)), UNITS[m.group(2)]
    # radix 23p0 for whole numbers, 16p7 for fractions
    if v == int(v):
        mant, radix = int(v), 0
    else:
        mant, radix = int(round(v * 128)), 1
    return ((mant & 0xffffff) << 8) | (radix << 4) | unit

def main():
    apk, entry, old, new = sys.argv[1:5]
    pat = struct.pack('<HBBI', 8, 0, 5, complex_dim(old))
    rep = struct.pack('<HBBI', 8, 0, 5, complex_dim(new))
    zin = zipfile.ZipFile(apk)
    data = zin.read(entry)
    n = data.count(pat)
    if n != 1:
        raise SystemExit('%s: %s occurs %d times in %s' % (apk, old, n, entry))
    data = data.replace(pat, rep)
    tmp = apk + '.tmp'
    zout = zipfile.ZipFile(tmp, 'w')
    for info in zin.infolist():
        zout.writestr(info, data if info.filename == entry else zin.read(info.filename))
    zout.close()
    zin.close()
    shutil.move(tmp, apk)
    print('%s: %s %s -> %s' % (apk, entry, old, new))

if __name__ == '__main__':
    main()
