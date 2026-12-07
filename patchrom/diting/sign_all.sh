#!/bin/bash
# Sign every apk of out/ZIP/system with the platform key. patchrom's
# sign.sh signs app/ and framework/ with testkey and leaves priv-app/ alone,
# so framework-res (testkey) and the system-uid apps (platform) disagree and
# PackageManager drops them ("no signatures that match ... android.uid.system").
# One key for all keeps every shared uid consistent.
set -e
K=$PORT_ROOT/build/security
n=0
for apk in $(find out/ZIP/system -name '*.apk'); do
    # third-party prebuilts keep their own signature (no platform key for them)
    case $apk in */app/Bromite.apk) continue ;; esac
    zip -qd $apk 'META-INF/*' 2>/dev/null || true
    java -jar $PORT_ROOT/tools/signapk.jar $K/platform.x509.pem $K/platform.pk8 $apk $apk.signed
    zipalign -f 4 $apk.signed $apk
    rm $apk.signed
    n=$((n + 1))
done
echo "signed $n apks with platform"

# Apps that verify their own signature keep MIUI's: GuardProvider embeds
# Tencent's TMS SDK, which throws "Invaild signature!" when re-signed (the
# provider then crash-loops and takes SecurityCenter down). Only for apps
# that are unchanged by the port and share no uid with platform-signed apps.
KEEP_MIUI_SIG="app/GuardProvider.apk"
for rel in $KEEP_MIUI_SIG; do
    orig=$PORT_ROOT/miui/${DENSITY:-XXHDPI}/system/$rel
    [ -f $orig ] || orig=$PORT_ROOT/miui/XXHDPI/system/$rel
    [ -f out/ZIP/system/$rel ] && [ -f $orig ] || continue
    cp $orig out/ZIP/system/$rel
    echo "kept MIUI's signature: $rel"
done
