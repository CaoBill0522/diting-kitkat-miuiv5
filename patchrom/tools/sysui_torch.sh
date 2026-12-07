#!/bin/bash
# MiuiSystemUI: the torch toggle through IHardwareService.
#
# TorchServiceView looks for /sys/class/leds/flashlight or spotlight; diting
# has neither, so it falls back to opening the camera, which this port does
# not have, and the torch never lights. The PMIC flash LEDs need two writes
# (led:torch_N current, then led:switch_0 to fire them), so instead of one
# sysfs file SystemUI now calls IHardwareService.setFlashlightEnabled, which
# torch_leds.sh points at those LEDs in services.jar. FLASH_DEVICES[0] becomes
# led:torch_0/brightness, so the sysfs (not camera) branch is taken.
#
# usage: sysui_torch.sh MiuiSystemUI.apk   (before signing)
set -e
APK=$(readlink -f "$1")
T=$(mktemp -d)
trap 'rm -rf $T' EXIT
TOOLS=/srv/patchrom/tools
cd $T
python3 -c "import zipfile,sys; zipfile.ZipFile(sys.argv[1]).extract('classes.dex', '.')" "$APK"
java -jar $TOOLS/baksmali.jar -o smali classes.dex
python3 - smali/com/android/systemui/TorchServiceView.smali <<'PY'
import sys, re
f = sys.argv[1]
s = open(f, encoding='utf-8').read()
if 'diting: torch' in s:
    sys.exit('already patched')
old = '"/sys/class/leds/flashlight/brightness"'
a = s.index('.method static constructor <clinit>()V')
b = s.index('.end method', a)
assert s[a:b].count(old) == 1
s = s[:a] + s[a:b].replace(old, '"/sys/class/leds/led:torch_0/brightness"') + s[b:]

a = s.index('.method private declared-synchronized setFlashMode(I)V')
b = s.index('.end method', a)
m = s[a:b]
w = re.compile(r'    new-instance v6, Ljava/io/FileWriter;\n.*?'
               r'invoke-virtual \{v6\}, Ljava/io/FileWriter;->close\(\)V\n', re.S)
assert len(w.findall(m)) == 1, 'FileWriter block'
new = '''    # diting: torch through IHardwareService (LightsService drives the LEDs)
    const/4 v7, 0x0

    if-ne p1, v11, :kk_torch_set

    const/4 v7, 0x1

    :kk_torch_set
    const-string v8, "hardware"

    invoke-static {v8}, Landroid/os/ServiceManager;->getService(Ljava/lang/String;)Landroid/os/IBinder;

    move-result-object v8

    invoke-static {v8}, Landroid/os/IHardwareService$Stub;->asInterface(Landroid/os/IBinder;)Landroid/os/IHardwareService;

    move-result-object v8

    invoke-interface {v8, v7}, Landroid/os/IHardwareService;->setFlashlightEnabled(Z)V
'''
m = w.sub(lambda _: new, m)
s = s[:a] + m + s[b:]
open(f, 'w', encoding='utf-8').write(s)
PY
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
echo "sysui_torch: TorchServiceView uses IHardwareService.setFlashlightEnabled"
