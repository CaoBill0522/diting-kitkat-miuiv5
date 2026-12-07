#!/bin/bash
# Add the 32-bit half of the stock runtime (bin/linker, lib/bionic) and of
# VNDK v31 (lib/) to /data/kkapex, so 32-bit stock vendor code (the Adreno
# GLES driver) runs in the stock tree too. Needs out/apex from
# tools/kkaudio-provision.sh. ~17 MB on /data.
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
A=$HERE/out/apex
adb() { "$HERE/tools/adbr" "$@"; }
D=/data/kkapex
adb shell "mkdir -p $D/com.android.runtime/lib $D/com.android.vndk.v31"
adb push "$A/rt/lib/bionic" $D/com.android.runtime/lib/ >/dev/null
adb push "$A/rt/bin/linker" $D/com.android.runtime/bin/ >/dev/null
adb push "$A/vndk31/lib" $D/com.android.vndk.v31/ >/dev/null
adb shell "cd $D/com.android.runtime/lib && for l in ld-android libbase libc++ liblzma libprocinfo libunwindstack; do ln -sf /system/lib/\$l.so \$l.so; done; chmod 755 $D/com.android.runtime/bin/linker; ls $D/com.android.runtime/lib/bionic $D/com.android.vndk.v31/lib | grep -c so"
