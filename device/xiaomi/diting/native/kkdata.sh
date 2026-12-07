#!/system/bin/sh
# kkdata: the stock netmgrd for mobile data, in the stock tree.
#
# Data goes through IPA: rmnet_ipa0 (rmnet_ipa3, once ipam is ready and the
# modem is up; modules loaded by rproc.sh) with rmnet_dataN links on it
# (rmnet_core). netmgrd sets that up as on stock: QMI DPM open port, WDA data
# format (QMAPv5, aggregation), the rmnet_data0..5 links (mux 1..6) and their
# reverse (iWLAN) links, and a WDS client per mux. When a call on a mux comes
# up (started by libkkril on the same mux) it brings the link up and gives it
# the address.
#
# netmgrd runs with /kk/libkknetd.so preloaded (shim/kknetd.c): its netd
# client would wait forever for Android's netd HIDL HAL, and netmgrd then
# aborts on the first call. With it no service manager is needed (the
# wakelock lookups just fail).
# Started by rproc.sh after kkmodem.
log() { echo "kkdata: $*" > /dev/kmsg; }
R=/data/kkstock/root

i=0
while [ ! -e /sys/class/net/rmnet_ipa0 ] && [ $i -lt 120 ]; do
    sleep 1
    i=$((i + 1))
done
[ -e /sys/class/net/rmnet_ipa0 ] || { log "no rmnet_ipa0 after ${i}s"; exit 1; }
# the stock tree (kkaudio.sh mounts it)
while [ ! -x $R/vendor/bin/netmgrd ] && [ $i -lt 180 ]; do
    sleep 1
    i=$((i + 1))
done
log "rmnet_ipa0 and stock tree after ${i}s"

# as netmgrd.rc does: the socket directory (netmgrd runs as radio once it
# has set up), the recovery state (emptied at every boot), buffer sizes
mkdir -p /dev/socket/netmgr $R/data/vendor/netmgr/recovery $R/data/vendor/kk
chown 1001:1001 /dev/socket/netmgr
chmod 750 /dev/socket/netmgr
: > $R/data/vendor/netmgr/recovery/recovery_info
chmod 666 $R/data/vendor/netmgr/recovery/recovery_info
echo 16777216 > /proc/sys/net/core/rmem_max
echo 8388608 > /proc/sys/net/core/wmem_max
# the stub where the vendor linker namespace may load it from
cp /kk/libkknetd.so $R/data/vendor/kk/libkknetd.so
chmod 644 $R/data/vendor/kk/libkknetd.so

while true; do
    rm -f /dev/socket/netmgr/*
    /sbin/kkchroot $R /system/bin/env LD_PRELOAD=/data/vendor/kk/libkknetd.so /vendor/bin/netmgrd
    log "netmgrd exited ($?)"
    sleep 2
done
