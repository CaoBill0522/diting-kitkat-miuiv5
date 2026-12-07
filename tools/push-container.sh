#!/bin/bash
# Stage the built KitKat root + system as a container rootfs and push it to
# the phone at /data/local/kk (phase P2). Needs a finished build in aosp-kk.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
SERIAL=${SERIAL:-11207189}
export ADB_LIBUSB=1
OUT=/srv/aosp/out/target/product/diting
STAGE="$HERE/out/container"
rm -rf "$STAGE" && mkdir -p "$STAGE"

# Copy root/ and system/ out of the Docker volume as one tarball.
docker run --rm -v aosp-kk:/srv/aosp:ro -v "$STAGE":/o alpine sh -c "
  cd $OUT && tar -cf /o/kk.tar root system"
cd "$STAGE" && mkdir rootfs && tar -xf kk.tar -C rootfs && rm kk.tar
R="$STAGE/rootfs/root"
rmdir "$R/system" 2>/dev/null || true
mv "$STAGE/rootfs/system" "$R/system"
# Container tweaks: minimal init.rc, mini-ueventd instead of coldboot.
cp "$HERE/device/xiaomi/diting/container/init.rc" "$R/init.rc"
rm -f "$R/sbin/ueventd"
cp "$HERE/probe/mini-ueventd" "$R/sbin/ueventd"
touch "$R/.kk_container"
# Symlinks normally made by the full build.
ln -sf mksh "$R/system/bin/sh"
# GLES: the Adreno driver (persist.kk.egl=sw for the software renderer).
rm -f "$R/system/lib/egl/libGLES_agl.so"
for t in cat chmod chown cp date dd df dmesg getprop setprop kill ln ls lsmod \
         mkdir mount mv netstat ps reboot rm rmdir sleep start stop sync top \
         touch umount uptime watchprops wipe id ifconfig insmod log getevent \
         sendevent route schedtop renice ionice nandread newfs_msdos notify \
         printenv r restorecon runcon chcon iftop ioctl lsof md5 smd vmstat; do
    ln -sf toolbox "$R/system/bin/$t"
done
tar -C "$STAGE/rootfs" -czf "$STAGE/kk-root.tgz" root
ls -la "$STAGE/kk-root.tgz"

"$HERE/tools/adbx" push "$STAGE/kk-root.tgz" "$HERE/probe/kkns" \
    "$HERE/device/xiaomi/diting/container/kk-container.sh" /data/local/tmp/
"$HERE/tools/adbx" shell su -c "'
  mkdir -p /data/local/kk && cd /data/local/kk && rm -rf root &&
  tar -xzf /data/local/tmp/kk-root.tgz &&
  mv /data/local/tmp/kkns /data/local/tmp/kk-container.sh . &&
  chmod 755 kkns root/init root/sbin/ueventd && rm /data/local/tmp/kk-root.tgz &&
  du -sh root'"
