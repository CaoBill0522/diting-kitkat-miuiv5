#!/system/bin/sh
# Boot the Qualcomm remote processors and what depends on them:
#   1. mount the stock modem partition (vfat, "NON-HLOS") read-only at
#      /firmware; the kernel loads the DSP firmware directly from it
#   2. load the stock audio modules (vendor_dlkm) BEFORE the ADSP, as stock
#      does: audio_pkt (/dev/aud_pasthru_adsp) only works if its GPR device
#      appears after the driver registered; loaded later, the driver probes
#      the existing device and then resets itself to "init" ("dev is in
#      reset", every write fails with ENETRESET)
#   3. start the ADSP (needs kkpdmapper, the protection-domain mapper)
#   4. start healthd once the ADSP's battery (pmic_glink) shows up, so the
#      framework's BatteryService sees the real battery
#   5. wait for the sound card, then start kkaudio (the stock AGM player)
#   6. start kksensors (SLPI + sscrpcd, uses the stock tree kkaudio mounts)
#   7. start kkmodem (MPSS + rmt_storage/tftp_server, after kksensors mounts persist)
#      (the IPA/rmnet modules for mobile data are loaded with the audio ones)
#   8. start kkdata (stock netmgrd: rmnet_data links for mobile data)
log() { echo "rproc: $*" > /dev/kmsg; }

slot=
while read k eq v; do
    [ "$k" = androidboot.slot_suffix ] && slot=${v//\"/}
done < /proc/bootconfig
[ -n "$slot" ] || slot=_a
dev=
for u in /sys/class/block/*/uevent; do
    if grep -q "^PARTNAME=modem$slot\$" $u; then
        d=${u%/uevent}
        dev=/dev/block/${d##*/}
    fi
done
if ! grep -q " /firmware " /proc/mounts; then
    # owners/modes as stock (/vendor/firmware_mnt): the kernel loader reads
    # it as root, the stock tftp_server (uid 2903, group system) for the modem
    mount -t vfat -o ro,nosuid,nodev,noexec,uid=1000,gid=1000,dmask=227,fmask=337 $dev /firmware
fi
log "modem$slot ($dev) on /firmware: $?"
echo -n /firmware/image > /sys/module/firmware_class/parameters/path

cd /kk/modules/audio
for m in $(cat order.txt); do
    n=${m%.ko}
    n=${n//-/_}
    grep -q "^$n " /proc/modules || insmod $m || log "insmod $m failed"
done
log "audio modules loaded"

# IPA + rmnet (mobile data; vendor_dlkm, stock's modules.load order with
# rmnet_perf after rmnet_shs, which it needs). ipa_clientsm is required: ipam
# registers its API with ipa_fmwk ("IPA driver is now in ready state") only
# once its clients have registered, and until then rmnet_ipa0 does not appear
# and every ipa_get_ep_mapping() WARNs (netmgrd: "Embedded datapath not
# supported"). ipa_clientsm needs rndisipam.
cd /kk/modules/ipa
for m in $(cat order.txt); do
    grep -q "^${m%.ko} " /proc/modules || insmod $m || log "insmod $m failed"
done
log "ipa modules loaded"

for name in ${KK_RPROC:-adsp}; do
    for r in /sys/class/remoteproc/remoteproc*; do
        case "$(cat $r/name)" in
        *remoteproc-$name)
            [ "$(cat $r/state)" = running ] || echo start > $r/state
            log "$name: $(cat $r/state)";;
        esac
    done
done

i=0
while [ ! -e /sys/class/power_supply/battery/capacity ] && [ $i -lt 10 ]; do
    sleep 1   # toolbox sleep takes whole seconds
    i=$((i + 1))
done
log "battery after ${i}s: $(cat /sys/class/power_supply/battery/capacity 2>&1)"
start healthd

i=0
while ! grep -q waipio /proc/asound/cards && [ $i -lt 10 ]; do
    sleep 1
    i=$((i + 1))
done
log "sound: $(cat /proc/asound/cards)"
start kkaudio
start kksensors
start kkmodem
start kkdata
