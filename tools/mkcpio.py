#!/usr/bin/env python3
"""Write a newc cpio archive (root-owned) from a directory tree.

    mkcpio.py OUT DIR [NAME=SRC:MODE ...]

Modes come from the files on disk; extra NAME=SRC:MODE arguments add or
replace entries (MODE in octal, e.g. init=probe/kkshim:0750).
"""
import os
import stat
import sys


def header(ino, mode, size, name, nlink=1):
    fields = [ino, mode, 0, 0, nlink, 0, size, 0, 0, 0, 0, len(name) + 1, 0]
    return b"070701" + b"".join(b"%08X" % f for f in fields)


def pad(n):
    return b"\0" * ((4 - n % 4) % 4)


def main():
    out, root, extra = sys.argv[1], sys.argv[2], sys.argv[3:]
    overrides = {}
    for e in extra:
        name, rest = e.split("=", 1)
        src, mode = rest.rsplit(":", 1)
        overrides[name] = (src, int(mode, 8))

    entries = []  # (name, mode, data)
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()
        rel = os.path.relpath(dirpath, root)
        for d in dirnames:
            p = os.path.join(dirpath, d)
            name = os.path.normpath(os.path.join(rel, d))
            st = os.lstat(p)
            if stat.S_ISLNK(st.st_mode):
                entries.append((name, stat.S_IFLNK | 0o777, os.readlink(p).encode()))
            else:
                entries.append((name, stat.S_IFDIR | stat.S_IMODE(st.st_mode), b""))
        for f in sorted(filenames):
            p = os.path.join(dirpath, f)
            name = os.path.normpath(os.path.join(rel, f))
            if name in overrides:
                continue
            st = os.lstat(p)
            if stat.S_ISLNK(st.st_mode):
                entries.append((name, stat.S_IFLNK | 0o777, os.readlink(p).encode()))
            elif stat.S_ISREG(st.st_mode):
                entries.append((name, stat.S_IFREG | stat.S_IMODE(st.st_mode), open(p, "rb").read()))
    for name, (src, mode) in overrides.items():
        entries = [e for e in entries if e[0] != name]
        entries.append((name, stat.S_IFREG | mode, open(src, "rb").read()))

    with open(out, "wb") as o:
        ino = 300000
        for name, mode, data in entries:
            ino += 1
            nb = name.encode()
            h = header(ino, mode, len(data), nb, 2 if stat.S_ISDIR(mode) else 1)
            o.write(h + nb + b"\0" + pad(len(h) + len(nb) + 1) + data + pad(len(data)))
        h = header(0, 0, 0, b"TRAILER!!!")
        o.write(h + b"TRAILER!!!\0" + pad(len(h) + 11))
    print("%s: %d entries" % (out, len(entries)))


if __name__ == "__main__":
    main()
