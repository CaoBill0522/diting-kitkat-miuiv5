#!/bin/bash
# Write out/system/kksystem.img.gz into the free tail of super (sectors
# 15049952 + 1572864, the area kkshim mounts as /system), from a running
# KitKat. Nothing else in super is touched: the area is outside every
# partition in the LP metadata. The image goes over in CHUNK_MB (32) MiB pieces through
# /data/local/tmp (opcust is small) and every piece is read back and checked.
#
# After writing, reboot (or fastboot boot an image with the new kkshim):
# /system comes from super from then on.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
export SERIAL=${SERIAL:-kk-diting}
adb() { "$HERE/tools/adbx" "$@"; }
IMG="$HERE/out/system/kksystem.img"
START=15049952
LEN=1572864
# piece size in MiB: a piece and its read-back sit in /data/local/tmp at
# once, so /data needs 2 x MB free (a 128 MiB piece failed on a full /data)
MB=${CHUNK_MB:-32}
CHUNK=$((MB * 1024 * 1024))

[ -f "$IMG" ] && [ "$IMG" -nt "$IMG.gz" ] || gunzip -kf "$IMG.gz"
size=$(stat -f %z "$IMG")
[ "$size" -eq $((LEN * 512)) ] || { echo "image is $size bytes, expected $((LEN * 512))"; exit 1; }

# map the area read-write (kk_sysw; kkshim's own mapping is kk_sys). The
# kkdm in /sbin of older boot images has no rw option: use this tree's.
adb push "$HERE/device/xiaomi/diting/stock/bin/kkdm" /data/local/tmp/kkdm >/dev/null
out=$(adb shell "chmod 755 /data/local/tmp/kkdm; super=; for u in /sys/class/block/*/uevent; do grep -q '^PARTNAME=super\$' \$u && d=\${u%/uevent} && super=/dev/block/\${d##*/}; done; [ \$(cat /sys/class/block/\${super##*/}/size) = 17825792 ] && /data/local/tmp/kkdm kk_sysw \$super $START $LEN rw" | tr -d '\r')
dm=${out%% *}
# already mapped by an earlier, interrupted run?
[ "${dm#dm-}" != "$dm" ] || dm=$(adb shell 'for n in /sys/block/dm-*/dm/name; do [ "$(cat $n)" = kk_sysw ] && d=${n%/dm/name} && echo ${d##*/}; done' | tr -d '\r')
[ -n "$dm" ] && [ "${dm#dm-}" != "$dm" ] || { echo "kkdm failed: $out"; exit 1; }
DEV=/dev/block/$dm
for i in $(seq 1 10); do adb shell "[ -b $DEV ]" && break; sleep 1; done
echo "writing $IMG to $DEV"

n=$(( (size + CHUNK - 1) / CHUNK ))
tmp=$(mktemp -d)
for i in $(seq ${FIRST:-0} $((n - 1))); do
    dd if="$IMG" of="$tmp/c" bs=1048576 skip=$((i * MB)) count=$MB 2>/dev/null
    want=$(md5 -q "$tmp/c")
    for t in 1 2 3 4 5; do
        adb push "$tmp/c" /data/local/tmp/kksys.chunk >/dev/null 2>&1 &&
            [ "$(adb shell md5 /data/local/tmp/kksys.chunk | awk '{print $1}')" = "$want" ] && break
        echo "push of piece $i failed, retrying"; sleep 3
    done
    adb shell "dd if=/data/local/tmp/kksys.chunk of=$DEV bs=1048576 seek=$((i * MB)) 2>/dev/null; rm /data/local/tmp/kksys.chunk; sync"
    # (toolbox md5 does not read stdin)
    got=$(adb shell "dd if=$DEV of=/data/local/tmp/kksys.rb bs=1048576 skip=$((i * MB)) count=$MB 2>/dev/null; md5 /data/local/tmp/kksys.rb; rm /data/local/tmp/kksys.rb" | awk '{print $1}')
    if [ "$got" != "$want" ]; then
        echo "piece $i: read back $got, expected $want"
        exit 1
    fi
    echo "piece $((i + 1))/$n ok"
done
rm -rf "$tmp"
echo "done: $DEV"
