#!/bin/bash
# MiuiSystemUI: keep the media volume across silent mode.
#
# PhoneStatusBar's RINGER_MODE_CHANGED receiver saves the music volume and
# sets it to 0 when the phone goes silent/vibrate, and puts the saved value
# back when it returns to normal. It reads the volume with getStreamVolume(),
# which on KitKat returns 0 while the stream is muted. The MIUI recorder
# mutes music and switches to silent together when it starts recording, so
# 0 is saved, nothing is restored, and media stays at 0 afterwards (games
# and music silent). Read getLastAudibleStreamVolume() instead: the index
# regardless of mute.
#
# usage: sysui_music_vol.sh MiuiSystemUI.apk   (before signing)
set -e
APK=$(readlink -f "$1")
T=$(mktemp -d)
trap 'rm -rf $T' EXIT
TOOLS=/srv/patchrom/tools
F=smali/com/android/systemui/statusbar/phone/PhoneStatusBar\$31.smali
cd $T
python3 -c "import zipfile,sys; zipfile.ZipFile(sys.argv[1]).extract('classes.dex', '.')" "$APK"
java -jar $TOOLS/baksmali.jar -o smali classes.dex
n=$(grep -c 'Landroid/media/AudioManager;->getStreamVolume(I)I' "$F" || true)
# two calls: music (3) at the mute/restore decision, FM (10) after it; patch both
sed -i 's#Landroid/media/AudioManager;->getStreamVolume(I)I#Landroid/media/AudioManager;->getLastAudibleStreamVolume(I)I#' "$F"
java -jar $TOOLS/smali.jar -o classes.dex smali
python3 - "$APK" classes.dex <<'PY'
import sys, zipfile, shutil
apk, dex = sys.argv[1], sys.argv[2]
tmp = apk + '.tmp'
with zipfile.ZipFile(apk) as zi, zipfile.ZipFile(tmp, 'w') as zo:
    for it in zi.infolist():
        if it.filename == 'classes.dex':
            zo.write(dex, 'classes.dex', zipfile.ZIP_DEFLATED)
        else:
            zo.writestr(it, zi.read(it.filename))
shutil.move(tmp, apk)
PY
echo "sysui_music_vol: patched $n getStreamVolume call(s) in PhoneStatusBar\$31"
