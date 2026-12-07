#!/system/bin/sh
# kksensors: the Qualcomm Sensor Core for sensors.diting.
#
# The sensors (ambient light, ...) are driven by the SSC in the SLPI's
# sensors user PD. That PD loads its libraries from the dsp partition
# (/vendor/dsp/sdsp) and reads its registry and calibration from
# persist/sensors through the stock /vendor/bin/sscrpcd (FastRPC listener),
# which runs here in the read-only stock tree that kkaudio.sh mounts.
# sensors.diting then talks to the SSC over QMI/QRTR on its own.
#
# dsp is mounted read-only (ext4, noload: no journal replay), persist
# read-write with stock's options: KitKat is the phone's only system now
# (2026-12-06), so the SSC's registry/calibration writes and the modem's rfs
# files (kkmodem.sh) go to the real partition as on stock. Copy of persist
# before the switch: backup/persist on the computer. Started by rproc.sh.
log() { echo "kksensors: $*" > /dev/kmsg; }
R=/data/kkstock/root
SD=/data/kksd                     # the stock tree's /data
C="/sbin/kkchroot $R"

slot=
while read k eq v; do
    [ "$k" = androidboot.slot_suffix ] && slot=${v//\"/}
done < /proc/bootconfig
[ -n "$slot" ] || slot=_a
part() {
    for u in /sys/class/block/*/uevent; do
        if grep -q "^PARTNAME=$1\$" $u; then
            d=${u%/uevent}
            echo /dev/block/${d##*/}
        fi
    done
}

# --- 1. the stock tree (kkaudio.sh) -------------------------------------
i=0
while ! grep -q " $R/apex " /proc/mounts && [ $i -lt 60 ]; do
    sleep 1
    i=$((i + 1))
done
grep -q " $R/apex " /proc/mounts || { log "no stock tree, no sensors"; exit 1; }

# --- 2. SLPI --------------------------------------------------------------
for r in /sys/class/remoteproc/remoteproc*; do
    case "$(cat $r/name)" in
    *remoteproc-slpi)
        [ "$(cat $r/state)" = running ] || echo start > $r/state
        log "slpi: $(cat $r/state)";;
    esac
done

# --- 3. dsp and persist ---------------------------------------------------
grep -q " $R/vendor/dsp " /proc/mounts || mount -t ext4 -o ro,noload $(part dsp$slot) $R/vendor/dsp
grep -q " $R/mnt " /proc/mounts || mount -t tmpfs -o mode=0755 tmpfs $R/mnt
mkdir -p $R/mnt/vendor/persist
chmod 0755 $R/mnt/vendor  # tftp_server (kkmodem.sh) runs as uid 2903
grep -q " $R/mnt/vendor/persist " /proc/mounts || \
    mount -t ext4 -o noatime,nosuid,nodev,barrier=1 $(part persist) $R/mnt/vendor/persist || \
    log "mount persist failed"
log "dsp: $(grep -c " $R/vendor/dsp " /proc/mounts), persist: $(grep -c " $R/mnt/vendor/persist" /proc/mounts)"

# --- 4. sscrpcd -----------------------------------------------------------
while true; do
    $C /vendor/bin/sscrpcd sensorspd
    log "sscrpcd exited ($?)"
    sleep 2
done
