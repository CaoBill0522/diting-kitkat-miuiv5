#!/usr/bin/env python
"""Set one attribute of one element in a compiled (binary) XML inside an apk.

usage: axml_set_attr.py APK ENTRY LINE ATTR OLD NEW
  LINE  source line number of the element (aapt d xmltree shows it)
  ATTR  android attribute name, e.g. paddingRight
  OLD/NEW dimensions like 6dip, -3dip, 2.5dp (whole and .5 values,
        dip/dp/px/sp); OLD must match the current value, or be "none" to
        add the attribute to an element that does not have it

Adding needs the attribute name already in the file's resource map (some
element of the file uses it); the new attribute goes in resource id order,
as aapt writes them, and the chunk and file sizes grow by 20 bytes. The apk is rewritten with every other entry as it was
(sign it afterwards). axml_set_dim.py is the simpler tool when the value is
unique in the file.
"""
import re
import shutil
import struct
import sys
import zipfile

UNITS = {'px': 0, 'dip': 1, 'dp': 1, 'sp': 2}
# android attribute ids (frameworks/base/core/res/res/values/public.xml)
ATTRS = {
    'paddingLeft': 0x010100d6, 'paddingTop': 0x010100d7,
    'paddingRight': 0x010100d8, 'paddingBottom': 0x010100d9,
    'layout_marginLeft': 0x010100f7, 'layout_marginTop': 0x010100f8,
    'layout_marginRight': 0x010100f9, 'layout_marginBottom': 0x010100fa,
    'layout_width': 0x010100f4, 'layout_height': 0x010100f5,
    'minWidth': 0x0101013f,
}


def complex_dim(s):
    m = re.match(r'^(-?\d+(?:\.\d+)?)(px|dip|dp|sp)$', s)
    if not m:
        raise SystemExit('bad dimension ' + s)
    v, unit = float(m.group(1)), UNITS[m.group(2)]
    if v == int(v):
        mant, radix = int(v), 0
    else:
        mant, radix = int(round(v * 128)), 1
    return ((mant & 0xffffff) << 8) | (radix << 4) | unit


def patch(data, line, attr_id, old, new):
    data = bytearray(data)
    typ, hsz, size = struct.unpack_from('<HHI', data, 0)
    if typ != 0x0003:
        raise SystemExit('not a binary XML')
    resmap = []
    off, hits = hsz, 0
    while off < len(data):
        typ, hsz, size = struct.unpack_from('<HHI', data, off)
        if typ == 0x0180:                       # resource id map
            n = (size - hsz) // 4
            resmap = list(struct.unpack_from('<%dI' % n, data, off + hsz))
        elif typ == 0x0102:                     # start element
            lineno = struct.unpack_from('<I', data, off + 8)[0]
            ext = off + hsz
            astart, asize, acount = struct.unpack_from('<HHH', data, ext + 8)
            if lineno == line and old is None:
                return insert(data, off, ext, astart, asize, acount, resmap, attr_id, new)
            if lineno == line:
                for i in range(acount):
                    a = ext + astart + i * asize
                    name = struct.unpack_from('<I', data, a + 4)[0]
                    if name >= len(resmap) or resmap[name] != attr_id:
                        continue
                    vsize, _, dtype, val = struct.unpack_from('<HBBI', data, a + 12)
                    if dtype != 0x05 or val != old:
                        raise SystemExit('line %d: attribute is type 0x%x value 0x%x, '
                                         'not the expected dimension 0x%x'
                                         % (line, dtype, val, old))
                    struct.pack_into('<I', data, a + 16, new)
                    hits += 1
        off += size
    if hits != 1:
        raise SystemExit('line %d: attribute 0x%08x found %d times' % (line, attr_id, hits))
    return bytes(data)


def insert(data, off, ext, astart, asize, acount, resmap, attr_id, new):
    if attr_id not in resmap:
        raise SystemExit('attribute 0x%08x is not in the resource map' % attr_id)
    name = resmap.index(attr_id)
    ns, pos = None, acount
    for i in range(acount):
        a = ext + astart + i * asize
        ans, aname = struct.unpack_from('<II', data, a)
        rid = resmap[aname] if aname < len(resmap) else 0xffffffff
        if rid == attr_id:
            raise SystemExit('element already has attribute 0x%08x' % attr_id)
        if rid != 0xffffffff and ns is None:
            ns = ans                            # the android namespace
        if rid > attr_id and pos == acount:
            pos = i
    if ns is None:
        raise SystemExit('element has no android attribute to take the namespace from')
    attr = struct.pack('<IIIHBBI', ns, name, 0xffffffff, 8, 0, 0x05, new)
    at = ext + astart + pos * asize
    data[at:at] = attr
    struct.pack_into('<I', data, off + 4, struct.unpack_from('<I', data, off + 4)[0] + len(attr))
    struct.pack_into('<H', data, ext + 12, acount + 1)
    for k in (14, 16, 18):                      # id/class/style index, 1-based
        idx = struct.unpack_from('<H', data, ext + k)[0]
        if idx and idx - 1 >= pos:
            struct.pack_into('<H', data, ext + k, idx + 1)
    struct.pack_into('<I', data, 4, len(data))
    return bytes(data)


def main():
    apk, entry, line, attr, old, new = sys.argv[1:7]
    attr_id = ATTRS.get(attr)
    if attr_id is None:
        raise SystemExit('unknown attribute ' + attr)
    zin = zipfile.ZipFile(apk)
    data = patch(zin.read(entry), int(line), attr_id,
                 None if old == 'none' else complex_dim(old), complex_dim(new))
    tmp = apk + '.tmp'
    zout = zipfile.ZipFile(tmp, 'w')
    for info in zin.infolist():
        zout.writestr(info, data if info.filename == entry else zin.read(info.filename))
    zout.close()
    zin.close()
    shutil.move(tmp, apk)
    print('%s: %s line %s %s %s -> %s' % (apk, entry, line, attr, old, new))


if __name__ == '__main__':
    main()
