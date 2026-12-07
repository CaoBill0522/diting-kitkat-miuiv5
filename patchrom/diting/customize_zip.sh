#!/bin/bash
# diting fixups on the unpacked MIUI system ($1 = out/ZIP)
set -e
Z=$1
# keep our build.prop values that the hardware needs (density, no RIL,
# GLES 3 on Adreno); MIUI's set_build_prop.sh only edits version fields
grep -q '^ro.sf.lcd_density=' $Z/system/build.prop || echo 'ro.sf.lcd_density=480' >> $Z/system/build.prop
# eng build: StrictMode flashes a red border around the screen whenever an
# app touches disk or network on its main thread (MIUI apps do, often)
grep -q '^persist.sys.strictmode.disable=' $Z/system/build.prop || echo 'persist.sys.strictmode.disable=1' >> $Z/system/build.prop
# brightness slider in auto mode = auto-brightness adjustment (MIUI's
# ToggleManager and DisplayPowerController both read this; default off on 4.4,
# then the slider does nothing while auto brightness is on)
grep -q '^persist.power.useautobrightadj=' $Z/system/build.prop || echo 'persist.power.useautobrightadj=true' >> $Z/system/build.prop
# Bluetooth feature: without it SystemServer skips BluetoothManagerService,
# BluetoothAdapter.getDefaultAdapter() is null and MIUI's keyguard
# (connectBLEDevice) crashes SystemUI. (Also in device.mk for the next build.)
for f in android.hardware.bluetooth.xml android.hardware.bluetooth_le.xml; do
    [ -f $Z/system/etc/permissions/$f ] || cp /srv/aosp/frameworks/native/data/etc/$f $Z/system/etc/permissions/
done

# MIUI's status bar puts the Wi-Fi icon 6dip into the mobile signal icons
# (layout_marginRight -6dip on wifi_combo, the 72px icon has only 10px of
# empty space on its right). Without a SIM nothing follows it, the signal
# cluster ends 6dip before the icon does and its right edge is cut off:
# -3dip keeps it tight against the battery without clipping.
python3 /srv/patchrom/kktools/axml_set_dim.py $Z/system/priv-app/MiuiSystemUI.apk \
    res/layout/signal_cluster_view.xml -6dip -3dip

# MiuiSystemUI saves the media volume as 0 when the recorder mutes music and
# turns on silent mode together, and media stays muted after recording
# (see the script).
/srv/patchrom/kktools/sysui_music_vol.sh $Z/system/priv-app/MiuiSystemUI.apk

# Status bar vs. the 90 px (30 dp) rounded corners and the camera hole
# (x 577-643 of 1220, inside the 117 px bar). MIUI pads the icon row by
# 6dip only, so the first notification icon and the clock reach into the
# corners; and the notification icon area (weight 1) runs under the hole
# when there are many icons. Row padding 16dip; the icon area keeps 150dip
# free on its right, so with the narrowest right-hand group (battery +
# clock) the icons still end left of the hole. The ticker line gets the
# same 16dip. (Line numbers from `aapt d xmltree`.)
A=$Z/system/priv-app/MiuiSystemUI.apk
S=/srv/patchrom/kktools/axml_set_attr.py
python3 $S $A res/layout/status_bar_simple.xml 34 paddingLeft 6dip 16dip
python3 $S $A res/layout/status_bar_simple.xml 34 paddingRight 6dip 16dip
python3 $S $A res/layout/status_bar_simple.xml 42 paddingRight 6dip 150dip
python3 $S $A res/layout/status_bar.xml 42 paddingLeft 6dip 16dip
python3 $S $A res/layout/status_bar.xml 67 paddingRight 10dip 16dip
# The recorder, in-call and drive-mode bars (returnToRecorderScreen etc.)
# replace the whole status bar while active and have no padding at all: the
# recorder icon sits at x 0 under the left corner, the battery under the
# right one. Add 16dip each side (axml_set_attr.py "none" inserts it).
for l in 89 122 178; do
    python3 $S $A res/layout/status_bar.xml $l paddingLeft none 16dip
    python3 $S $A res/layout/status_bar.xml $l paddingRight none 16dip
done

# Root certificates: KitKat's 2014 set has expired or lost roots (Let's
# Encrypt ISRG, current DigiCert/GlobalSign...), so HTTPS fails in the browser.
# device/xiaomi/diting/cacerts is the CA set of the stock Android 13
# conscrypt APEX, renamed to KitKat's subject_hash_old names, expired ones
# removed (synced to /w by tools/mkboot.sh).
C=/w/device/xiaomi/diting/cacerts
[ $(ls $C | wc -l) -gt 100 ] || { echo "missing $C"; exit 1; }
rm -rf $Z/system/etc/security/cacerts && mkdir $Z/system/etc/security/cacerts
cp $C/* $Z/system/etc/security/cacerts/

# SntpClient: reject Kiss-o'-Death replies, or the clock stays in 1970 after
# boot (see the script).
/srv/patchrom/kktools/sntp_check.sh $Z/system/framework/framework.jar

# Auto brightness: 2 s / 4 s debounce and a linear adjustment slider that
# reaches full brightness (see the script).
bash /srv/patchrom/kktools/dpc_autobright.sh $Z/system/framework/services.jar

# Torch: LightsService drives led:torch_0/1 + led:switch_0, and the SystemUI
# toggle goes through it instead of the camera (see the scripts).
bash /srv/patchrom/kktools/torch_leds.sh $Z/system/framework/services.jar
bash /srv/patchrom/kktools/sysui_torch.sh $Z/system/priv-app/MiuiSystemUI.apk

# Telephony: with a SIM, NetworkPolicyManagerService makes NetworkStatsService
# assert bandwidth control (no xt_qtaguid in GKI) and system_server crash-loops.
bash /srv/patchrom/kktools/nss_bandwidth.sh $Z/system/framework/services.jar

# Bromite 81 (Chromium 81): KitKat's own WebView is Chromium 30 and cannot be
# updated. System app because /data is small; libs in system/vendor/lib, see
# device/xiaomi/diting/apps/Bromite/README. sign_all.sh leaves it signed by
# Bromite.
B=/w/device/xiaomi/diting/apps/Bromite/Bromite.apk
cp $B $Z/system/app/Bromite.apk
python3 - $B $Z/system/vendor/lib <<'PY'
import sys, zipfile, os
z = zipfile.ZipFile(sys.argv[1])
for n in z.namelist():
    if n.startswith('lib/armeabi-v7a/') and n.endswith('.so'):
        out = os.path.join(sys.argv[2], os.path.basename(n))
        open(out, 'wb').write(z.read(n))
        os.chmod(out, 0o644)
PY
