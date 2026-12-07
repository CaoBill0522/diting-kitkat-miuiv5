#!/bin/bash
# One-time setup for kkaudio: put the stock runtime (bionic, linker64) and
# VNDK v31 libraries on KitKat's /data (opcust) as /data/kkapex, which
# kkaudio.sh bind-mounts as /apex in the read-only stock tree.
#
# The libraries come from the stock APEXes on system_a / system_ext_a (read
# from the phone while it runs KitKat with the stock tree mounted, or with
# --from-dir from an earlier run). The APEX payloads are ext4 images; they are
# unpacked with debugfs on the build server (no root, nothing mounted).
#
# usage: tools/kkaudio-provision.sh          (phone in KitKat, kkaudio ran once)
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
A=$HERE/out/apex
export SERIAL=${SERIAL:-kk-diting}
adb() { "$HERE/tools/adbx" "$@"; }
R=/data/kkstock/root
mkdir -p "$A"

unpack() {  # unpack APEX $1 (path on the phone) into $A/$2
    [ -d "$A/$2/lib64" ] && return
    adb pull "$1" "$A/$2.apex"
    (cd "$A" && unzip -o -q "$2.apex" apex_payload.img && mv apex_payload.img "$2.img")
    scp -q "$A/$2.img" kkbuild:/tmp/kk-$2.img
    ssh kkbuild "rm -rf /tmp/kk-$2 && mkdir /tmp/kk-$2 && debugfs -R 'rdump / /tmp/kk-$2' /tmp/kk-$2.img >/dev/null 2>&1 && tar czf /tmp/kk-$2.tgz -C /tmp/kk-$2 ."
    scp -q kkbuild:/tmp/kk-$2.tgz "$A/" && mkdir -p "$A/$2" && tar xzf "$A/kk-$2.tgz" -C "$A/$2"
}
unpack $R/system/apex/com.android.runtime.apex rt
unpack $R/system_ext/apex/com.android.vndk.v31.apex vndk31

D=/data/kkapex
adb shell "mkdir -p $D/com.android.runtime/bin $D/com.android.runtime/lib64 $D/com.android.vndk.v31"
adb push "$A/rt/lib64/bionic" $D/com.android.runtime/lib64/
adb push "$A/rt/bin/linker64" $D/com.android.runtime/bin/
adb push "$A/vndk31/lib64" $D/com.android.vndk.v31/
# the runtime APEX links these back to /system (stock tree: stock /system)
adb shell "cd $D/com.android.runtime/lib64 && for l in ld-android libbase libc++ liblzma libprocinfo libunwindstack; do ln -sf /system/lib64/\$l.so \$l.so; done; chmod 755 $D/com.android.runtime/bin/linker64"
adb shell "ls $D/com.android.runtime/lib64/bionic $D/com.android.vndk.v31/lib64 | grep -c so"
