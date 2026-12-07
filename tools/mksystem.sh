#!/bin/bash
# Build out/system/kksystem.img.gz: the system partition image kkshim mounts
# as /system from the free tail of super (ext4, label "kksystem", 768 MiB,
# owners and modes from the built-in fs_config via make_ext4fs -a system).
#
# usage: tools/mksystem.sh [SYSTEM_DIR_ON_KKBUILD]
#   default: the KitKat /system that tools/mkboot.sh staged
#            (/srv/aosp/out/kkboot/ramdisk/system; run KK_REMOTE=1 mkboot.sh first)
# Write it to the phone with tools/kksys-write.sh.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${1:-/srv/aosp/out/kkboot/ramdisk/system}"
mkdir -p "$HERE/out/system"
ssh kkbuild "docker run -i --rm -v /srv/aosp:/srv/aosp -v /srv/kk/w:/w -v /srv/patchrom:/srv/patchrom kk-build bash -s" <<EOF 2>&1 | grep -v 'detected host platform'
set -e
mkdir -p /w/out/system
rm -f /w/out/system/kksystem.img /w/out/system/kksystem.img.gz
/srv/aosp/out/host/linux-x86/bin/make_ext4fs -l 768M -a system -L kksystem /w/out/system/kksystem.img "$SRC"
du -sh "$SRC"
gzip -1 /w/out/system/kksystem.img
ls -l /w/out/system/
EOF
rsync -a --progress kkbuild:/srv/kk/w/out/system/kksystem.img.gz "$HERE/out/system/" | tail -1
ls -l "$HERE/out/system/kksystem.img.gz"
