#!/bin/bash
# services.jar: MIUI's torch (IHardwareService.setFlashlightEnabled) on the
# diting flash LEDs.
#
# LightsService writes "1"/"0" to /sys/class/leds/spotlight/brightness, which
# this kernel does not have. The PMIC flash driver has led:torch_N (current,
# 0..500) and led:switch_N (fires the LEDs); init.diting.rc gives these nodes
# to system. setFlashlightEnabled now sets torch_0/torch_1 and switch_0;
# getFlashlightEnabled reads torch_0.
#
# usage: torch_leds.sh services.jar
set -e
JAR=$(readlink -f "$1")
T=$(mktemp -d)
trap 'rm -rf $T' EXIT
TOOLS=/srv/patchrom/tools
cd $T
python3 -c "import zipfile,sys; zipfile.ZipFile(sys.argv[1]).extract('classes.dex', '.')" "$JAR"
java -jar $TOOLS/baksmali.jar -o smali classes.dex
python3 - 'smali/com/android/server/LightsService$1.smali' <<'PY'
import sys
f = sys.argv[1]
s = open(f, encoding='utf-8').read()
if 'kkWrite' in s:
    sys.exit('already patched')
L = '/sys/class/leds/'
CLS = 'Lcom/android/server/LightsService$1;'
OLD = L + 'spotlight/brightness'

# getFlashlightEnabled: first byte of torch_0 ("0" = off)
a = s.index('.method public getFlashlightEnabled()Z')
b = s.index('.end method', a)
m = s[a:b]
assert m.count('"%s"' % OLD) == 1
s = s[:a] + m.replace('"%s"' % OLD, '"%sled:torch_0/brightness"' % L) + s[b:]

# setFlashlightEnabled: keep the permission check, replace the write
a = s.index('.method public setFlashlightEnabled(Z)V')
b = s.index('.end method', a)
m = s[a:b]
c = m.index('    :cond_24\n')
def w(path, val):
    return ('    const-string v0, "%s%s"\n\n    const-string v1, "%s"\n\n'
            '    invoke-static {v0, v1}, %s->kkWrite(Ljava/lang/String;Ljava/lang/String;)V\n\n'
            % (L, path, val, CLS))
body = ('    :cond_24\n    # diting: torch on led:torch_0/1 + led:switch_0\n'
        '    if-eqz p1, :kk_torch_off\n\n'
        + w('led:torch_0/brightness', '150') + w('led:torch_1/brightness', '150')
        + w('led:switch_0/brightness', '1') + '    return-void\n\n    :kk_torch_off\n'
        + w('led:switch_0/brightness', '0') + w('led:torch_0/brightness', '0')
        + w('led:torch_1/brightness', '0') + '    return-void\n')
s = s[:a] + m[:c] + body + s[b:]

s += '''
.method private static kkWrite(Ljava/lang/String;Ljava/lang/String;)V
    .registers 4

    :try_start_0
    new-instance v0, Ljava/io/FileOutputStream;

    invoke-direct {v0, p0}, Ljava/io/FileOutputStream;-><init>(Ljava/lang/String;)V

    invoke-virtual {p1}, Ljava/lang/String;->getBytes()[B

    move-result-object v1

    invoke-virtual {v0, v1}, Ljava/io/FileOutputStream;->write([B)V

    invoke-virtual {v0}, Ljava/io/FileOutputStream;->close()V
    :try_end_0
    .catch Ljava/lang/Exception; {:try_start_0 .. :try_end_0} :catch_0

    return-void

    :catch_0
    move-exception v0

    return-void
.end method
'''
open(f, 'w', encoding='utf-8').write(s)
PY
java -jar $TOOLS/smali.jar -o classes.dex smali
python3 - "$JAR" classes.dex <<'PY'
import sys, zipfile, shutil
jar, dex = sys.argv[1], sys.argv[2]
tmp = jar + '.tmp'
with zipfile.ZipFile(jar) as zi, zipfile.ZipFile(tmp, 'w') as zo:
    for it in zi.infolist():
        if it.filename == 'classes.dex':
            zo.write(dex, 'classes.dex', zipfile.ZIP_DEFLATED)
        else:
            zo.writestr(it, zi.read(it.filename))
shutil.move(tmp, jar)
PY
echo "torch_leds: setFlashlightEnabled drives led:torch_0/1 + led:switch_0"
