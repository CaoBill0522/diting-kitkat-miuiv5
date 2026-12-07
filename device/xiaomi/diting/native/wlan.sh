#!/system/bin/sh
# Start the QCA6490 Wi-Fi driver (stock qca_cld3 from vendor_dlkm). Its
# firmware is in /lib/firmware (ramdisk). Writing ON to /dev/wlan powers the
# chip over PCIe, loads amss/m3/board data and creates wlan0.
log() { echo "wlan: $*" > /dev/kmsg; }
# cnss2 defers the driver until cold-boot calibration, which starts once
# user space says the file systems (firmware) are ready.
echo 1 > /sys/kernel/cnss/fs_ready
insmod /kk/modules/qca_cld3_qca6490.ko
log "insmod qca6490: $?"
i=0
while [ ! -e /dev/wlan ] && [ $i -lt 10 ]; do sleep 1; i=$((i + 1)); done
echo ON > /dev/wlan
log "ON written"
i=0
while [ ! -e /sys/class/net/wlan0 ] && [ $i -lt 30 ]; do sleep 1; i=$((i + 1)); done
log "wlan0 after ${i}s: $(ls /sys/class/net)"
