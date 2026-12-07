#!/system/bin/sh
# kkaudio: play KitKat's audio through the stock AudioReach stack.
#
# The DSP graphs need the stock 64-bit AGM/GSL libraries and ACDB data. They
# run here in a read-only "stock tree": the stock system, vendor, system_ext
# and odm logical partitions, mapped read-only out of super with kkdm and
# mounted as erofs, with the runtime (bionic) and VNDK v31 libraries from the
# stock APEXes under /apex. audio.primary.diting writes a WAV stream into a
# FIFO; kkagmd (shim/kkagmd.c, built against the stock libagmmixer) plays
# it on the speaker backend, and records the main mic into a second FIFO
# that the HAL reads. Both directions are in one process: two processes
# using AGM at once break the ADSP sessions until a reboot.
#
# Started by rproc.sh once the sound card is up. Needs /data/kkapex (see
# tools/kkaudio-provision.sh); never writes to any stock partition.
log() { echo "kkaudio: $*" > /dev/kmsg; }
R=/data/kkstock/root
SD=/data/kksd                     # the stock tree's /data
FIFO=$SD/kkaudio/out.fifo
S=/kk/stock
C="/sbin/kkchroot $R"

# --- 1. the stock tree --------------------------------------------------
slot=
while read k eq v; do
    [ "$k" = androidboot.slot_suffix ] && slot=${v//\"/}
done < /proc/bootconfig
[ -n "$slot" ] || slot=_a
if [ "$slot" != _a ]; then
    log "slot $slot: only the _a extents are known, no audio"
    exit 1
fi
super=
for u in /sys/class/block/*/uevent; do
    if grep -q "^PARTNAME=super\$" $u; then
        d=${u%/uevent}
        super=/dev/block/${d##*/}
    fi
done

# name start length (sectors of super, from the LP metadata of slot _a)
map() {
    out=$(/sbin/kkdm kk_$1 $super $2 $3) || { log "kkdm $1 failed"; return 1; }
    n=/dev/block/${out%% *}
    i=0
    while [ ! -b $n ] && [ $i -lt 5 ]; do   # ueventd makes the node
        sleep 1
        i=$((i + 1))
    done
    echo $n
}
mkdir -p $R $SD/vendor/audio $SD/kkaudio
grep -q " $R " /proc/mounts || mount -t erofs -o ro $(map system 7020544 1546784) $R
grep -q " $R/vendor " /proc/mounts || mount -t erofs -o ro $(map vendor 10102784 3111128) $R/vendor
grep -q " $R/system_ext " /proc/mounts || mount -t erofs -o ro $(map system_ext 8568832 1533832) $R/system_ext
grep -q " $R/odm " /proc/mounts || mount -t erofs -o ro $(map odm 2048 35384) $R/odm
# the stock partitions are mounted now (tools/kkaudio-provision.sh reads the
# APEXes from them), but nothing runs without the libraries from /data/kkapex
if [ ! -e /data/kkapex/com.android.runtime/bin/linker64 ]; then
    log "/data/kkapex missing (run tools/kkaudio-provision.sh), no audio"
    exit 1
fi
if ! grep -q " $R/apex " /proc/mounts; then
    mount -o bind /data/kkapex $R/apex
    mount -o bind /dev $R/dev
    mount -t proc proc $R/proc
    mount -t sysfs sysfs $R/sys
    mount -o bind $S $R/linkerconfig          # ld.config.txt
    mount -o bind $SD $R/data
    # in-process AGM instead of the HIDL client (see shim/agmclient_shim.c)
    mount -o bind $S/libagmclient.so $R/vendor/lib64/libagmclient.so
fi
log "stock tree: $(grep -c " $R" /proc/mounts) mounts"

# --- 2. helpers the stock libraries expect ------------------------------
/sbin/kklogd                      # liblog -> warnings and errors to kmsg
mkdir -p /dev/dma_heap            # ueventd (KitKat) puts heaps in /dev
for h in /sys/class/dma_heap/*; do
    n=${h##*/}
    [ -e /dev/dma_heap/$n ] || ln -s /dev/$n /dev/dma_heap/$n
done

# --- 3. speaker amps (two CS35L41, "T"op and "B"ottom) ------------------
# As stock: PCM through the amps' DSP running the Cirrus speaker protection
# (firmware + stock tunings in the ramdisk's /lib/firmware, from stock
# /vendor/firmware; mkboot.sh), with each speaker's factory-calibrated
# resistance from persist (audio/crus_calr.txt,).
# Without it (PCM straight from the TDM port) loud parts overdrive the
# speakers. Until persist is there (kksensors.sh mounts it) the amps play
# straight from the TDM port at a lower gain. kkagmd changes the top amp to
# receiver mode during calls on the earpiece and puts this back after.
M0="$C /system/bin/tinymix -D 0"
mkdir -p $SD/kk
rm -f $SD/kk/amp_dsp
for a in T B; do
    $M0 "$a PCM Source" ASP
    $M0 "$a AMP PCM Gain" ${KK_AMP_GAIN_ASP:-14}
    $M0 "$a AMP Enable Switch" 1
done
(
    P=$R/mnt/vendor/persist/audio/crus_calr.txt
    i=0
    while [ ! -e $P ] && [ $i -lt 120 ]; do
        sleep 1
        i=$((i + 1))
    done
    calT=; calB=
    while read ch name colon val rest; do
        case "$name" in
        T) calT=$val;;
        B) calB=$val;;
        esac
    done < $P
    if [ -z "$calT" ] || [ -z "$calB" ]; then
        log "no amp calibration in persist: amps stay without protection"
        exit 0
    fi
    $M0 "T Calibration Resistance" $calT
    $M0 "B Calibration Resistance" $calB
    for a in T B; do
        $M0 "$a DSP1 Firmware" Protection
        $M0 "$a DSP1 Preload Switch" 1
    done
    i=0
    while [ $i -lt 10 ]; do      # the firmware loads in the background
        sleep 1
        i=$((i + 1))
        dmesg | grep -q "cirrus firm para B-cs35l41" && break
    done
    for a in T B; do
        $M0 "$a ASPTX Ref" Ref
        $M0 "$a Digital PCM Volume" 817
        $M0 "$a AMP PCM Gain" ${KK_AMP_GAIN:-17}
        $M0 "$a Fast Use Case Delta File" $a-music.txt
        $M0 "$a Fast Use Case Switch Enable" 1
        $M0 "$a PCM Source" DSP
    done
    echo 1 > $SD/kk/amp_dsp           # kkagmd: the amps may use the DSP
    log "amps: DSP protection on (calibration T $calT B $calB)"
) &

# --- 4. main mic (amic1: WCD938x ADC1 -> SoundWire -> TX DEC2) ----------
# The capture graph reads CODEC_DMA-LPAIF_RXTX-TX-3; these route the main
# (bottom) mic to it. The MTP "speaker mic" DMIC path is silent here.
M=$M0
$M "TX DMIC MUX2" ZERO
$M "TX DEC2 MUX" SWR_MIC
$M "TX_DEC2 Volume" 102
$M "TX SMIC MUX2" SWR_MIC4
$M "TX_AIF1_CAP Mixer DEC2" 1
$M "ADC1 ChMap" SWRM_TX2_CH1
$M "ADC1 Volume" ${KK_MIC_GAIN:-20}   # 1.5 dB steps, 0-20 (above 20 it gets quieter); 8 (stock) is ~18 dB too quiet without the stock DSP gain
$M "TX1 MODE" ADC_LP
$M "ADC1_MIXER Switch" 1
$M "AMIC1_MIXER Switch" 1

# --- 5. the FIFOs and kkagmd --------------------------------------------
chmod 0755 $SD
chown media:audio $SD/kkaudio
chmod 0770 $SD/kkaudio
for f in out in voice; do
    [ -p $SD/kkaudio/$f.fifo ] || $C /system/bin/toybox mkfifo /data/kkaudio/$f.fifo
    chown media:audio $SD/kkaudio/$f.fifo     # KitKat chown: USER:GROUP
    chmod 0660 $SD/kkaudio/$f.fifo
done
mkdir -p $SD/kk                   # /data/kk: vendor namespace (ld.config.txt)
cp $S/kkagmd $SD/kk/kkagmd
chmod 0755 $SD/kk/kkagmd
log "ready"
while true; do
    # waits on both FIFOs for the HAL; only returns if it dies
    $C /data/kk/kkagmd > /dev/null 2>&1
    r=$?
    log "kkagmd exit $r"
    # 2: another kkagmd holds the lock (started by hand); wait for it
    [ $r -eq 2 ] && sleep 5 || sleep 1
done
