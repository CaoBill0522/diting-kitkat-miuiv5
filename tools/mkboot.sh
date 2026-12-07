#!/bin/bash
# Pack out/boot/kk-boot.img for phase P3: stock GKI kernel + a ramdisk with
# kkshim as /init, KitKat's init as /init.kk, and the whole (small) KitKat
# /system inside the ramdisk. The stock vendor_boot stays untouched; the
# bootloader prepends its ramdisk (kernel modules in /lib/modules).
#
# Test with `fastboot boot out/boot/kk-boot.img` only. Never flash it.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$HERE/out/boot"
rm -f "$HERE/out/boot/ramdisk.cpio" "$HERE/out/boot/ramdisk.lz4"

# 1. Stage the ramdisk and build the cpio (KitKat's mkbootfs applies the
#    right owners and modes from fs_config).
#    KK_REMOTE=1 stages on the build server (ssh kkbuild, /srv/aosp there)
#    and copies the cpio back.
STAGE='
set -e
mkdir -p /w/out/boot
O=/srv/aosp/out/target/product/diting
R=/srv/aosp/out/kkboot/ramdisk
rm -rf /srv/aosp/out/kkboot && mkdir -p $R
cp -a $O/root/. $R/
rm -rf $R/system && cp -a $O/system $R/system

# The bootloader refuses larger boot images ("Load Error": a 231 MB image
# boots, 243 MB does not), so leave out what the port does not need yet.
rm -rf $R/system/tts $R/system/app/VideoEditor.* $R/system/app/Email.* \
       $R/system/app/Exchange2.* $R/system/lib/libvideoeditor*

# init chain: kkshim -> KitKat init
mv $R/init $R/init.kk
cp /w/probe/kkshim $R/init && chmod 0750 $R/init
ln -sf ../init.kk $R/sbin/ueventd

# native config: the stock KitKat init.rc imports init.diting.rc
# (androidboot.hardware=diting on the cmdline). healthd is "critical" there,
# which would reboot into recovery if it keeps failing without a battery
# driver (no ADSP): drop that flag.
sed -i "/^service healthd \/sbin\/healthd$/,/^$/{/critical/d}" $R/init.rc
# rproc.sh starts healthd once the ADSP battery is there.
sed -i "/^service healthd \/sbin\/healthd$/a\    disabled" $R/init.rc
# device rc files straight from the tree (no rebuild needed to change them)
cp /w/device/xiaomi/diting/rootdir/init.diting.rc /w/device/xiaomi/diting/rootdir/ueventd.diting.rc $R/
# stock vendor_dlkm modules kkshim loads (touch)
mkdir -p $R/kk/modules && cp /w/device/xiaomi/diting/modules/*.ko $R/kk/modules/
cp /w/probe/kkpdmapper $R/sbin/kkpdmapper   # fs_config: sbin/* is 0750
mkdir -p $R/kk/modules/audio && cp /w/device/xiaomi/diting/modules/audio/* $R/kk/modules/audio/
mkdir -p $R/kk/modules/ipa && cp /w/device/xiaomi/diting/modules/ipa/* $R/kk/modules/ipa/
cp /w/device/xiaomi/diting/native/rproc.sh $R/kk/rproc.sh && chmod 0755 $R/kk/rproc.sh
cp /w/device/xiaomi/diting/native/wlan.sh $R/kk/wlan.sh && chmod 0755 $R/kk/wlan.sh
# audio: helpers for the read-only stock tree (kkaudio.sh)
cp /w/device/xiaomi/diting/native/kkaudio.sh $R/kk/kkaudio.sh && chmod 0755 $R/kk/kkaudio.sh
cp /w/device/xiaomi/diting/native/kksensors.sh $R/kk/kksensors.sh && chmod 0755 $R/kk/kksensors.sh
cp /w/device/xiaomi/diting/native/kkmodem.sh $R/kk/kkmodem.sh && chmod 0755 $R/kk/kkmodem.sh
cp /w/device/xiaomi/diting/native/kkdata.sh $R/kk/kkdata.sh && chmod 0755 $R/kk/kkdata.sh
cp /w/probe/libkknetd.so $R/kk/libkknetd.so   # LD_PRELOAD for netmgrd (shim/kknetd.c)
for t in kkdm kkchroot kklogd; do cp /w/device/xiaomi/diting/stock/bin/$t $R/sbin/$t; done
mkdir -p $R/kk/stock
cp /w/device/xiaomi/diting/stock/ld.config.txt /w/device/xiaomi/diting/stock/bin/libagmclient.so /w/device/xiaomi/diting/stock/bin/kkagmd $R/kk/stock/
# Wi-Fi firmware (QCA6490) for the kernel firmware loader
mkdir -p $R/lib/firmware && cp -r /w/device/xiaomi/diting/wlan/firmware/. $R/lib/firmware/
# Adreno 730 microcode, GMU and zap shader (stock /vendor/firmware is not on the path)
cp /w/device/xiaomi/diting/gpu/firmware/* $R/lib/firmware/
# CS35L41 amp DSP: speaker protection firmware + stock tunings (stock /vendor/firmware)
cp /w/device/xiaomi/diting/audio/firmware/* $R/lib/firmware/
cp /w/device/xiaomi/diting/native/usbbind.sh $R/usbbind.sh && chmod 0755 $R/usbbind.sh

# links a full build makes (kept for partial builds)
[ -e $R/system/bin/sh ] || ln -sf mksh $R/system/bin/sh
for t in cat chmod chown cp date dd df dmesg getprop setprop kill ln ls lsmod \
         mkdir mount mv netstat ps reboot rm rmdir sleep start stop sync top \
         touch umount uptime watchprops id ifconfig insmod log getevent \
         sendevent route renice ionice printenv md5 vmstat lsof; do
    [ -e $R/system/bin/$t ] || ln -sf toolbox $R/system/bin/$t
done
# GLES: the Adreno driver in /system/vendor/lib/egl (the KitKat loader finds
# lib{EGL,GLESv1_CM,GLESv2}_adreno there); setprop persist.kk.egl sw picks the
# software renderer (patch 0016). No libGLES_agl link: it would win the search.
rm -f $R/system/lib/egl/libGLES_agl.so

/srv/aosp/out/host/linux-x86/bin/mkbootfs $R > /w/out/boot/ramdisk.cpio
du -sh $R
'
if [ -n "${KK_REMOTE:-}" ]; then
    ssh kkbuild mkdir -p /srv/kk/w/probe /srv/kk/w/out/boot
    rsync -a "$HERE"/probe/kkshim "$HERE"/probe/kkpdmapper "$HERE"/probe/libkknetd.so kkbuild:/srv/kk/w/probe/
    rsync -a --delete "$HERE"/device/ kkbuild:/srv/kk/w/device/
    ssh kkbuild "docker run -i --rm -v /srv/aosp:/srv/aosp -v /srv/kk/w:/w kk-build bash -s" <<<"$STAGE" 2>&1 | grep -v 'detected host platform'
    rsync -a kkbuild:/srv/kk/w/out/boot/ramdisk.cpio "$HERE/out/boot/"
else
    docker run -i --rm -v aosp-kk:/srv/aosp -v "$HERE":/w kk-build bash -s <<<"$STAGE" 2>&1 | grep -v 'detected host platform'
fi
# The bootloader appends this to the vendor ramdisk, which is LZ4 legacy:
# the kernel's unlz4 runs to the end of the buffer, so a gzip archive after
# it fails to unpack (no /init -> panic). Ours must be LZ4 legacy too.
docker run --rm -v "$HERE":/w kk-sync lz4 -l -12 -f -q /w/out/boot/ramdisk.cpio /w/out/boot/ramdisk.lz4
ls -la "$HERE/out/boot/ramdisk.lz4"

# 2. boot image v4 with the stock kernel and the stock header values.
docker run --rm -v "$HERE":/w kk-sync python3 /w/tools/mkbootimg/mkbootimg.py \
    --header_version 4 --os_version 12.0.0 --os_patch_level 2026-06 \
    --kernel /w/stock/boot/kernel --ramdisk /w/out/boot/ramdisk.lz4 \
    --cmdline "printk.devkmsg=on log_buf_len=8M androidboot.hardware=diting ${KK_CMDLINE:-}" --output /w/out/boot/${KK_IMG:-kk-boot.img}
ls -la "$HERE/out/boot/${KK_IMG:-kk-boot.img}"
SZ=$(stat -f %z "$HERE/out/boot/${KK_IMG:-kk-boot.img}")
if [ "$SZ" -gt 236433408 ]; then
    echo "WARNING: image is $SZ bytes; the bootloader is known to load 236433408 and refuse 248979456" >&2
fi
