#!/bin/bash
# run the framework-res aapt step of porting.mk by hand on out/framework-res
# (debugging): aapt_fw.sh OUT.apk
M=/srv/patchrom/miui/src/miui/res-overlay/v5
O=""
[ -n "$NOOV" ] || for d in overlay/framework-res/res $M/platform/v19/frameworks/base/core/res/res $M/platform/v18/frameworks/base/core/res/res $M/platform/v17/frameworks/base/core/res/res $M/platform/v16/frameworks/base/core/res/res $M/common/frameworks/base/core/res/res; do
  [ -d $d ] && O="$O -S $d"
done
aapt p -f -x --wlan-replace Wi-Fi --wlan-replace WiFi --min-sdk-version 19 --target-sdk-version 19 $O \
  -S out/framework-res/res -A out/framework-res/assets -M out/framework-res/AndroidManifest.xml -F ${1:-/tmp/fw.apk} 2>&1 | grep -v "nothing matches\|no default" | tail -5
echo "aapt rc=${PIPESTATUS[0]}"
