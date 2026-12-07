#!/system/bin/sh
# Bind the adb gadget to the dwc3 controller, and keep it bound.
#
# dwc3-msm only creates the controller (a600000.dwc3, the UDC) once it knows
# the Type-C data role, which comes from pmic_glink/UCSI on the ADSP. Without
# the ADSP, force peripheral mode by hand. Once the ADSP runs, it manages the
# role and may tear the controller down and re-create it (the gadget's UDC
# binding is lost then), so this script stays and rebinds whenever needed.
log() { echo "usbbind: $*" > /dev/kmsg; }
SSUSB=/sys/devices/platform/soc/a600000.ssusb
G=/config/usb_gadget/g1

# 1. adbd has opened FunctionFS once ep1 exists (descriptors written).
i=0
while [ ! -e /dev/usb-ffs/adb/ep1 ] && [ $i -lt 30 ]; do
    sleep 1
    i=$((i + 1))
done
log "ffs ep1 after ${i}s"

forced=0
while true; do
    if [ -e /sys/class/udc/a600000.dwc3 ]; then
        if [ -z "$(cat $G/UDC)" ]; then
            echo a600000.dwc3 > $G/UDC
            log "bound: UDC=$(cat $G/UDC), mode=$(cat $SSUSB/mode)"
        fi
        forced=0
    else
        # No controller: give the normal (ADSP) path a few seconds, then
        # force peripheral mode.
        forced=$((forced + 1))
        if [ $forced -eq 3 ]; then
            log "no UDC, mode was '$(cat $SSUSB/mode)', forcing peripheral"
            echo peripheral > $SSUSB/mode
        fi
    fi
    sleep 2
done
