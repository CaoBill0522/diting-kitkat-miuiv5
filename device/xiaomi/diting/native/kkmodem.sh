#!/system/bin/sh
# kkmodem: boot the modem (MPSS) with the stock helpers it needs.
#
# The modem keeps its EFS (NV items, IMEI, RF calibration) in modemst1/
# modemst2 (+ fsg golden copy, fsc cookie) and reaches them through the stock
# rmt_storage (shared memory /dev/uio0), here on the real partitions as on
# stock (backups of the originals: backup/efs on the computer). The modem
# also reads and writes files through the stock tftp_server
# (/vendor/rfs/msm/mpss -> persist/rfs, /data/vendor/...), on the real
# persist partition (mounted read-write by kksensors.sh). /vendor/firmware_mnt
# is the modem partition rproc.sh mounted at /firmware.
#
# Runs in the read-only stock tree kkaudio.sh mounts; started by rproc.sh
# after kksensors (which mounts persist there).
log() { echo "kkmodem: $*" > /dev/kmsg; }
R=/data/kkstock/root
SD=/data/kksd                     # the stock tree's /data
C="/sbin/kkchroot $R"

part() {
    for u in /sys/class/block/*/uevent; do
        if grep -q "^PARTNAME=$1\$" $u; then
            d=${u%/uevent}
            echo /dev/block/${d##*/}
        fi
    done
}

# --- 1. stock tree with persist (kksensors.sh) ---------------------------
i=0
while ! grep -q " $R/mnt/vendor/persist " /proc/mounts && [ $i -lt 90 ]; do
    sleep 1
    i=$((i + 1))
done
grep -q " $R/mnt/vendor/persist " /proc/mounts || { log "no persist in the stock tree"; exit 1; }

# --- 2. rfs, firmware, data dirs ------------------------------------------
P=$R/mnt/vendor/persist
[ -d $P/rfs/msm/mpss ] && [ -d $P/rfs/shared ] && [ -d $P/hlos_rfs/shared ] || \
    log "persist has no rfs/msm/mpss, rfs/shared or hlos_rfs/shared"
grep -q " $R/vendor/firmware_mnt " /proc/mounts || mount -o bind /firmware $R/vendor/firmware_mnt
mkdir -p $SD/vendor/tombstones/rfs/modem $SD/vendor/tombstones/rfs/lpass $SD/vendor/mbnconfig \
         $SD/vendor/modem_config $SD/vendor/radio
chown -R 2903:1000 $SD/vendor/tombstones/rfs  # tftp_server (uid 2903) owns them on stock
# MCFG (carrier/hardware MBN) files: the modem reads them through tftp_server
# as /readonly/mbnconfig -> /data/vendor/mbnconfig, which the stock mbnota
# fills from the modem partition (and init.qcom.sh copies to modem_config for
# qcril). Same here, again whenever the modem partition's build changes.
M=$SD/vendor/mbnconfig/image/modem_pr/mcfg
U=configs/mbn_build_utc.txt
if ! $C /system/bin/toybox cmp -s /vendor/firmware_mnt/image/modem_pr/mcfg/$U \
        /data/vendor/mbnconfig/image/modem_pr/mcfg/$U 2>/dev/null; then
    rm -rf $SD/vendor/mbnconfig/image
    mkdir -p $M
    cp -r /firmware/image/modem_pr/mcfg/* $M/ && \
        cp /firmware/image/modem_pr/mbn_ota.txt $SD/vendor/mbnconfig/image/modem_pr/ 2>/dev/null
    rm -rf $SD/vendor/modem_config/*
    cp -r $M/configs/* $SD/vendor/modem_config/
    $C /system/bin/toybox chmod -R a+rX /data/vendor/mbnconfig /data/vendor/modem_config
    log "mbnconfig: $(cat $M/$U)"
fi

# --- 3. EFS -------------------------------------------------------------------
# The real partitions, as on stock: rmt_storage opens
# /dev/block/bootdevice/by-name/<name>. KitKat is to become the phone's only
# system (2026-12-06, the user's decision), so the modem keeps its NV state
# in modemst1/2 like it does under stock. Originals from before KitKat:
# backup/efs on the computer.
mkdir -p /dev/block/bootdevice/by-name
for p in modemst1 modemst2 fsg fsc; do
    l=/dev/block/bootdevice/by-name/$p
    [ -e $l ] && continue
    dev=$(part $p)
    [ -n "$dev" ] || { log "no $p partition"; exit 1; }
    ln -s $dev $l
done
log "efs: $(ls -l /dev/block/bootdevice/by-name | busybox awk '{print $(NF-2) $(NF-1) $NF}' | busybox tr '\n' ' ')"

# --- 4. helpers --------------------------------------------------------------
(while true; do $C /vendor/bin/rmt_storage; log "rmt_storage exited ($?)"; sleep 2; done) &
(while true; do $C /vendor/bin/tftp_server; log "tftp_server exited ($?)"; sleep 2; done) &
sleep 1

# --- 5. modem ------------------------------------------------------------------
for r in /sys/class/remoteproc/remoteproc*; do
    case "$(cat $r/name)" in
    *remoteproc-mss)
        [ "$(cat $r/state)" = running ] || echo start > $r/state
        log "mss: $(cat $r/state)";;
    esac
done
wait
