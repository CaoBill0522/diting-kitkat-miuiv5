#!/bin/bash
# Put out/system/kksystem.img.gz (tools/mkmiui.sh image) on the super tail
# and boot it, all with `fastboot boot` (nothing is flashed):
#   1. boot kk-boot-ramsys.img (KitKat on its ramdisk /system), stop its
#      framework at once so it does not write AOSP state into /data
#   2. WIPE=1: clear app data and /data/system (needed after re-signing or
#      when AOSP databases got in: "Can't downgrade database")
#   3. tools/kksys-write.sh (a failed piece: FIRST=<piece index> resumes)
#   4. boot kk-boot.img and wait for sys.boot_completed
# The phone must be in adb (KitKat or MIUI) or in fastboot.
set -euo pipefail
cd "$(dirname "$0")/.."
A=tools/adbr
export ADB_LIBUSB=1

to_fastboot() {
    fastboot devices | grep -q fastboot && return
    $A reboot bootloader
    for i in $(seq 60); do fastboot devices | grep -q fastboot && return; sleep 2; done
    echo "no fastboot device" >&2; exit 1
}
boot() {
    to_fastboot
    timeout 60 fastboot boot "$1"
    sleep 10
    for i in $(seq 60); do $A get-state 2>/dev/null | grep -q device && return; sleep 3; done
    echo "no adb after boot" >&2; exit 1
}

boot out/boot/kk-boot-ramsys.img
$A shell 'stop; echo 1 > /dev/.kk_keep; grep -o "kk.system=ramdisk" /proc/cmdline' | grep -q ramdisk \
    || { echo "not the ramdisk-/system boot" >&2; exit 1; }
# wipe first: kksys-write needs 2 x CHUNK_MB (default 32) MiB free in /data (a piece plus
# its read-back), and a full /data gave a false "read back" mismatch
if [ "${WIPE:-0}" = 1 ]; then
    $A shell 'rm -rf /data/data/* /data/system /data/dalvik-cache; echo wiped app data'
fi
$A shell 'rm -f /data/local/tmp/kksys.chunk /data/local/tmp/kksys.rb; df /data'
tools/kksys-write.sh 2>&1 | grep -v retrying | tail -1
boot out/boot/kk-boot.img
for i in $(seq 100); do
    [ "$($A shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ] && break
    sleep 5
done
$A shell 'getprop sys.boot_completed; ps | grep -E "system_server|systemui|com.miui.home"; ls /data/system/dropbox 2>/dev/null | grep -c crash'
