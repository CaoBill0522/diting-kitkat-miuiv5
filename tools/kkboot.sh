#!/bin/bash
# Get the phone to fastboot (from stock HyperOS or from KitKat), `fastboot
# boot` an image (never flash), wait for KitKat's adb and save dmesg.
# usage: tools/kkboot.sh [image] [seconds to wait before dmesg]
set -u
HERE="$(cd "$(dirname "$0")/.." && pwd)"
IMG="${1:-$HERE/out/boot/kk-boot.img}"
WAIT="${2:-40}"
export ADB_LIBUSB=1
adb_up() { for i in $(seq 1 10); do adb devices >/dev/null 2>&1 && return; adb kill-server >/dev/null 2>&1; sleep 1; done; }
ts() { date +%H:%M:%S; }

adb_up
if ! fastboot devices | grep -q fastboot; then
    if adb devices | grep -q "kk-diting.*device"; then
        echo "[$(ts)] KitKat -> bootloader"
        adb -s kk-diting shell setprop sys.powerctl reboot,bootloader
    elif adb devices | grep -q "11207189.*device"; then
        echo "[$(ts)] stock -> bootloader"
        adb -s 11207189 reboot bootloader
    fi
    for i in $(seq 1 90); do fastboot devices | grep -q fastboot && break; sleep 1; done
fi
fastboot devices | grep -q fastboot || { echo "no fastboot device"; exit 1; }
echo "[$(ts)] fastboot boot $(basename "$IMG")"
# Entered from KitKat, the bootloader sometimes refuses the image
# ("Load Error"); a fresh bootloader loads it.
if ! fastboot boot "$IMG" 2>&1 | tail -2 | grep -q OKAY; then
    echo "[$(ts)] load failed, rebooting the bootloader"
    fastboot reboot bootloader >/dev/null 2>&1
    for i in $(seq 1 60); do sleep 1; fastboot devices | grep -q fastboot && break; done
    fastboot boot "$IMG" 2>&1 | tail -1
fi
sleep 8   # the bootloader stays listed for a moment after "Booting OKAY"
T0=$(date +%s)
while [ $(( $(date +%s) - T0 )) -lt 120 ]; do
    fastboot devices | grep -q fastboot && { echo "[$(ts)] back in fastboot"; exit 1; }
    adb_up; adb devices 2>/dev/null | grep -q "kk-diting.*device" && break; sleep 2
done
i=$(( $(date +%s) - T0 ))
echo "[$(ts)] kk adb after ${i}s; waiting ${WAIT}s"
sleep "$WAIT"
adb_up
N="$HERE/out/logs/p2-dmesg-$(date +%H%M%S).txt"
adb -s kk-diting shell dmesg > "$N"
echo "dmesg: $N"
adb -s kk-diting shell getprop | grep -E "init.svc|boot_completed"
