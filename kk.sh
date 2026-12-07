#!/bin/bash
# Run a command in the KitKat build container with the device tree synced in.
# usage: ./kk.sh 'make -j12 surfaceflinger'
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
exec docker run --rm ${KK_NAME:+--name $KK_NAME} -v aosp-kk:/srv/aosp -v ccache-kk:/srv/ccache -v "$HERE":/w kk-build bash -c "
set -e
mkdir -p /srv/aosp/device/xiaomi && rsync -a --delete /w/device/xiaomi/diting/ /srv/aosp/device/xiaomi/diting/
cd /srv/aosp
[ -d .kkpatched ] || mkdir .kkpatched
for p in /w/patches/*.patch; do
  [ -e \"\$p\" ] || continue
  n=\$(basename \$p); proj=\$(head -1 \$p | sed -n 's/^# project: //p')
  [ -e .kkpatched/\$n ] && continue
  (cd \$proj && git apply --whitespace=nowarn \$p) && touch .kkpatched/\$n && echo applied \$n
done
[ -n \"\$(ccache -s 2>/dev/null | grep 'max cache size' | grep -v '50.0 G')\" ] && ccache -M 50G >/dev/null || true
source build/envsetup.sh >/dev/null
lunch full_diting-eng >/dev/null
$*
" 2>&1 | grep -v 'does not match the detected host platform'
